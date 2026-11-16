//! Servidor de quem transmite: a página, a sala (`/ws`, navegadores) e a
//! entrada de quem compartilha na jam (`/pub`). Tudo exige a chave `?k=`.

use crate::stream::Streamer;
#[cfg(target_os = "linux")]
use crate::capture;
use crate::{auto_quality, jam, room, viewers};
use axum::extract::ws::WebSocketUpgrade;
use axum::extract::{ConnectInfo, Query, State};
use axum::http::{HeaderMap, StatusCode, header};
use axum::response::{Html, IntoResponse, Response};
use axum::routing::get;
use std::collections::HashMap;
use std::net::SocketAddr;
use std::sync::Arc;
use std::sync::atomic::AtomicU32;

/// Tamanho máximo de uma mensagem de WebSocket: sem limite, qualquer um com o
/// link poderia encher a memória de quem transmite.
const BROWSER_MESSAGE_MAX: usize = 256 * 1024;
const PRESENTER_MESSAGE_MAX: usize = 8 * 1024 * 1024;
/// A página de quem assiste (transmissão normal e jam são a mesma página).
const PAGE: &str = include_str!("../web/index.html");
const COMMON_JS: &str = include_str!("../web/common.js");
const FAVICON_SVG: &str = include_str!("../assets/telinha.svg");
const FAVICON_ICO: &[u8] = include_bytes!("../assets/telinha.ico");

pub(crate) struct App {
    pub(crate) streamer: Arc<Streamer>,
    /// `--max-viewers`, se dado; senão o limite muda com a jam (ver `viewer_limit`).
    pub(crate) max_viewers: Option<usize>,
    /// Chave exigida em `?k=` (falta só escutando apenas em 127.0.0.1).
    pub(crate) key: Option<String>,
    /// Pelo túnel todo mundo chega de 127.0.0.1; o IP real vem do cabeçalho
    /// CF-Connecting-IP, que só é confiável nesse modo.
    pub(crate) tunnel: bool,
    pub(crate) viewers: viewers::Registry,
    pub(crate) bitrate: AtomicU32,
    /// Qualidade automática ligada (comando `quality auto`)?
    pub(crate) auto: std::sync::atomic::AtomicBool,
    /// Limites do automático para o encoder em uso.
    pub(crate) limits: auto_quality::Limits,
    pub(crate) shutdown: tokio::sync::watch::Sender<bool>,
    /// No anfitrião: a sala da jam (sempre existe) e o id da tela dele nela.
    pub(crate) room: Option<Arc<room::Room>>,
    /// Jam liberada? Desligada, o link é uma transmissão normal e ninguém
    /// entra para compartilhar (comando `jam on|off`).
    pub(crate) jam_on: tokio::sync::watch::Sender<bool>,
    /// Link da transmissão e o da página do próprio anfitrião (`?local=`).
    pub(crate) link: String,
    pub(crate) watch_link: String,
    pub(crate) local_presenter: Option<u64>,
    /// Jam, em quem entrou com `--join`.
    pub(crate) uplink: Option<Arc<jam::Uplink>>,
    #[cfg(target_os = "windows")]
    pub(crate) capture_api: String,
    /// Sessão do portal da tela em uso (trocada pelo comando `screen`).
    #[cfg(target_os = "linux")]
    pub(crate) capture: std::sync::Mutex<Option<capture::portal::Capture>>,
}

/// Rotas do servidor. A mesma página serve a transmissão normal e a jam.
pub(crate) fn router(app: Arc<App>) -> axum::Router {
    axum::Router::new()
        .route("/", get(page))
        .route("/ws", get(ws_handler))
        .route("/pub", get(jam_presenter_ws))
        .route("/common.js", get(|| async { ([(header::CONTENT_TYPE, "text/javascript; charset=utf-8")], COMMON_JS) }))
        .route("/favicon.svg", get(|| async { ([(header::CONTENT_TYPE, "image/svg+xml")], FAVICON_SVG) }))
        .route("/favicon.ico", get(|| async { ([(header::CONTENT_TYPE, "image/x-icon")], FAVICON_ICO) }))
        .with_state(app)
}

fn authorized(app: &App, query: &HashMap<String, String>) -> bool {
    app.key.as_ref().is_none_or(|key| query.get("k").is_some_and(|k| key_matches(key, k)))
}

/// A chave só tem letras e números: o que vier a mais é sujeira de copiar e
/// colar (a aspa do comando `telinha --join "…"`, um ponto final, um `>`),
/// e não deve virar "página não encontrada".
pub(crate) fn key_matches(key: &str, given: &str) -> bool {
    given.chars().filter(char::is_ascii_alphanumeric).eq(key.chars())
}

async fn page(Query(query): Query<HashMap<String, String>>, State(app): State<Arc<App>>) -> Response {
    if !authorized(&app, &query) {
        return StatusCode::NOT_FOUND.into_response();
    }
    ([(header::CACHE_CONTROL, "no-store")], Html(PAGE)).into_response()
}

/// Quantos navegadores cabem: `--max-viewers`, ou 4 numa transmissão normal
/// (cada um recebe a qualidade cheia do seu upload) e 12 na jam (a grade usa
/// miniaturas).
pub(crate) fn viewer_limit(explicit: Option<usize>, jam: bool) -> usize {
    explicit.unwrap_or(if jam { 12 } else { 4 })
}

impl App {
    /// `jam on|off`: com a jam desligada, o link volta a ser uma transmissão
    /// normal; quem entrou para compartilhar sai, e as páginas abertas
    /// recarregam na outra versão.
    pub(crate) fn set_jam(&self, on: bool) {
        if self.jam_on.send_replace(on) == on {
            return;
        }
        if let Some(room) = &self.room {
            room.set_max_members(viewer_limit(self.max_viewers, on));
            room.set_active(on);
        }
        if on {
            println!("Jam liberada: quem assiste pode compartilhar a tela também (`telinha --join {}`)", self.link);
            println!(
                "@jam {}",
                serde_json::json!({ "role": "host", "id": self.local_presenter, "link": self.link, "watch": self.watch_link, "toggled": true })
            );
        } else {
            println!("Jam desligada: o link voltou a ser só a sua tela");
            println!("@jam-off {{}}");
        }
    }
}

/// IP de quem conecta: pelo túnel todo mundo chega de 127.0.0.1, e o real vem
/// do cabeçalho CF-Connecting-IP (só confiável nesse modo).
fn client_ip(app: &App, peer: SocketAddr, headers: &HeaderMap) -> String {
    let ip = if app.tunnel {
        headers.get("cf-connecting-ip").and_then(|v| v.to_str().ok()).unwrap_or_default().trim().to_string()
    } else {
        peer.ip().to_string()
    };
    viewers::useful_ip(&ip)
}

async fn jam_presenter_ws(
    ws: WebSocketUpgrade,
    ConnectInfo(peer): ConnectInfo<SocketAddr>,
    headers: HeaderMap,
    Query(query): Query<HashMap<String, String>>,
    State(app): State<Arc<App>>,
) -> Response {
    if !authorized(&app, &query) {
        return StatusCode::NOT_FOUND.into_response();
    }
    let ip = client_ip(&app, peer, &headers);
    // Quadros do relé passam por aqui: um quadro-chave grande cabe com folga.
    ws.max_message_size(PRESENTER_MESSAGE_MAX)
        .max_frame_size(PRESENTER_MESSAGE_MAX)
        .on_upgrade(move |socket| jam::handle_presenter(socket, ip, app))
        .into_response()
}

async fn ws_handler(
    ws: WebSocketUpgrade,
    ConnectInfo(peer): ConnectInfo<SocketAddr>,
    headers: HeaderMap,
    Query(query): Query<HashMap<String, String>>,
    State(app): State<Arc<App>>,
) -> Response {
    if !authorized(&app, &query) {
        return StatusCode::NOT_FOUND.into_response();
    }
    let ip = client_ip(&app, peer, &headers);
    // O navegador só manda sinalização (SDP, ICE, diagnósticos): pouca coisa.
    let ws = ws.max_message_size(BROWSER_MESSAGE_MAX).max_frame_size(BROWSER_MESSAGE_MAX);
    let local = query.get("local").cloned().unwrap_or_default();
    ws.on_upgrade(move |socket| jam::handle_member(socket, ip, local, app)).into_response()
}

#[cfg(test)]
mod tests {
    use super::*;
    use futures_util::{SinkExt, StreamExt};
    use serde_json::{Value, json};
    use tokio_tungstenite::tungstenite::Message as WsMessage;

    #[test]
    fn key_survives_copy_and_paste_junk() {
        assert!(key_matches("WYsXv6597ADzL4WWJZT3", "WYsXv6597ADzL4WWJZT3"));
        assert!(key_matches("WYsXv6597ADzL4WWJZT3", "WYsXv6597ADzL4WWJZT3\""));
        assert!(key_matches("WYsXv6597ADzL4WWJZT3", "WYsXv6597ADzL4WWJZT3>."));
        assert!(!key_matches("WYsXv6597ADzL4WWJZT3", "WYsXv6597ADzL4WWJZT"));
        assert!(!key_matches("WYsXv6597ADzL4WWJZT3", "WYsXv6597ADzL4WWJZT3x"));
        assert!(!key_matches("WYsXv6597ADzL4WWJZT3", ""));
    }

    /// Quem transmite de verdade (fonte de teste, x264, som) com a sala e a
    /// tela dele nela, exigindo a chave `k`.
    fn test_app(key: &str) -> Arc<App> {
        gstreamer::init().unwrap();
        let settings = crate::capture::Settings {
            bitrate_kbps: 2000,
            fps: 30,
            profile: "constrained-baseline".into(),
            encoder: None,
            monitor: 0,
            monitor_handle: None,
            capture_api: "auto".into(),
            thumbnail: true,
        };
        let description = format!(
            "{} {}",
            crate::capture::test_description("x264enc", &settings),
            crate::capture::audio_description("audiotestsrc is-live=true wave=ticks")
        );
        let streamer = Arc::new(Streamer::new(&description, None, 30).unwrap());
        let publisher = Arc::new(crate::publisher::Publisher::new(streamer.clone()));
        let room = Arc::new(room::Room::new(5, 4));
        room.set_active(false);
        let id = room.next_id();
        let info = room::PresenterInfo {
            name: "Anfitrião".into(),
            os: "linux".into(),
            client: "host-client".into(),
            audio: true,
            version: "teste".into(),
        };
        room.add_presenter(id, info, room::Link::Local(publisher), true).unwrap();
        Arc::new(App {
            streamer,
            max_viewers: None,
            key: Some(key.into()),
            tunnel: false,
            viewers: viewers::Registry::default(),
            bitrate: AtomicU32::new(2000),
            auto: false.into(),
            limits: auto_quality::limits_for("x264enc"),
            shutdown: tokio::sync::watch::channel(false).0,
            room: Some(room),
            jam_on: tokio::sync::watch::channel(false).0,
            link: "http://teste".into(),
            watch_link: "http://teste/?local=host-client".into(),
            local_presenter: Some(id),
            uplink: None,
            #[cfg(target_os = "windows")]
            capture_api: "auto".into(),
            #[cfg(target_os = "linux")]
            capture: std::sync::Mutex::new(None),
        })
    }

    async fn http_status(addr: SocketAddr, path: &str) -> u16 {
        use tokio::io::{AsyncReadExt, AsyncWriteExt};
        let mut stream = tokio::net::TcpStream::connect(addr).await.unwrap();
        let request = format!("GET {path} HTTP/1.1\r\nHost: teste\r\nConnection: close\r\n\r\n");
        stream.write_all(request.as_bytes()).await.unwrap();
        let mut response = String::new();
        let _ = stream.read_to_string(&mut response).await;
        response.split_whitespace().nth(1).and_then(|c| c.parse().ok()).unwrap_or(0)
    }

    async fn next_json<S>(ws: &mut S, kind: &str) -> Value
    where
        S: futures_util::Stream<Item = Result<WsMessage, tokio_tungstenite::tungstenite::Error>> + Unpin,
    {
        let wait = async {
            while let Some(Ok(msg)) = ws.next().await {
                if let WsMessage::Text(text) = msg {
                    let v: Value = serde_json::from_str(&text).unwrap();
                    if v["type"] == kind {
                        return v;
                    }
                }
            }
            panic!("a conexão fechou antes de '{kind}'");
        };
        tokio::time::timeout(std::time::Duration::from_secs(10), wait).await.expect(kind)
    }

    /// O servidor de ponta a ponta: chave, página, sala, oferta WebRTC da tela
    /// de quem transmite, jam ligando sem recarregar, `/pub` recusado com a
    /// jam desligada e limite de tamanho das mensagens.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn server_end_to_end() {
        gstreamer::init().unwrap();
        if gstreamer::ElementFactory::find("x264enc").is_none() {
            eprintln!("x264enc indisponível; teste ignorado");
            return;
        }
        let app = test_app("Chave123");
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = listener.local_addr().unwrap();
        tokio::spawn(axum::serve(listener, router(app.clone()).into_make_service_with_connect_info::<SocketAddr>()).into_future());

        // A chave é exigida; sobra de copiar e colar (a aspa) é tolerada.
        assert_eq!(http_status(addr, "/").await, 404);
        assert_eq!(http_status(addr, "/?k=errada").await, 404);
        assert_eq!(http_status(addr, "/?k=Chave123%22").await, 200);
        let base = format!("ws://{addr}");
        assert!(tokio_tungstenite::connect_async(format!("{base}/ws")).await.is_err(), "WebSocket sem chave");

        // Navegador: entra, vê só a tela de quem transmite (com apelido, sem
        // ids) e recebe a oferta com vídeo e som ao pedir a qualidade cheia.
        let (mut ws, _) = tokio_tungstenite::connect_async(format!("{base}/ws?k=Chave123")).await.unwrap();
        let hello = json!({ "type": "hello", "name": "Ana", "device": "teste", "client": "navegador-1" });
        ws.send(WsMessage::Text(hello.to_string().into())).await.unwrap();
        let room = next_json(&mut ws, "room").await;
        assert_eq!(room["jam"], false);
        assert!(room.get("viewers").is_none());
        assert!(!room.to_string().contains("host-client"), "{room}");
        let host = &room["presenters"][0];
        assert_eq!(host["own"], false);
        let watch = json!({ "type": "watch", "sid": 1, "pub": host["id"], "layer": "high", "mode": "webrtc" });
        ws.send(WsMessage::Text(watch.to_string().into())).await.unwrap();
        let offer = loop {
            let signal = next_json(&mut ws, "signal").await;
            if signal["payload"]["type"] == "offer" {
                break signal["payload"]["sdp"].as_str().unwrap().to_string();
            }
        };
        assert!(offer.contains("m=video") && offer.contains("m=audio"));

        // Com a jam desligada, ninguém entra para compartilhar.
        let (mut presenter, _) = tokio_tungstenite::connect_async(format!("{base}/pub?k=Chave123")).await.unwrap();
        let refused = next_json(&mut presenter, "error").await;
        assert!(refused["text"].as_str().unwrap().contains("não liberou"));

        // Ligar a jam chega à página aberta, sem recarregar.
        app.set_jam(true);
        let room = next_json(&mut ws, "room").await;
        assert_eq!(room["jam"], true);

        // Mensagem grande demais derruba a conexão (não enche a memória).
        let huge = json!({ "type": "log", "text": "a".repeat(1 << 20) });
        let _ = ws.send(WsMessage::Text(huge.to_string().into())).await;
        let closed = tokio::time::timeout(std::time::Duration::from_secs(5), async {
            loop {
                match ws.next().await {
                    None | Some(Err(_)) | Some(Ok(WsMessage::Close(_))) => return true,
                    _ => {}
                }
            }
        })
        .await;
        assert_eq!(closed, Ok(true));
        app.streamer.shutdown();
    }
}
