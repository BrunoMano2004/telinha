#[cfg(target_os = "linux")]
mod audio;
#[cfg(any(target_os = "windows", test))]
mod audio_policy;
mod audio_rules;
mod auto_quality;
mod console;
mod jam;
mod open_url;
mod publisher;
mod room;
mod server;
mod viewers;
#[cfg(target_os = "windows")]
mod windows_audio;
mod capture;
mod stream;

use anyhow::{Context, Result};
use clap::Parser;
use gstreamer as gst;
use gstreamer::prelude::*;
use rand::Rng;
use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::process::Stdio;
use std::sync::Arc;
use std::sync::atomic::AtomicU32;
use stream::Streamer;

/// Tempo para a página se apresentar (nome, aparelho) antes de receber vídeo.
pub(crate) const HELLO_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(15);
const STUN_SERVER: &str = "stun://stun.l.google.com:19302";
pub(crate) const WS_PING_INTERVAL: std::time::Duration = std::time::Duration::from_secs(15);
pub(crate) const WS_DEAD_AFTER: std::time::Duration = std::time::Duration::from_secs(45);

/// Compartilhamento de tela leve e de baixa latência (WebRTC + encoder de hardware).
#[derive(Parser)]
#[command(version)]
struct Args {
    /// Endereço para escutar. Padrão: o IP do Tailscale desta máquina.
    #[arg(long)]
    bind: Option<IpAddr>,

    /// Recusa iniciar sem Tailscale quando nenhum --bind foi informado.
    #[arg(long)]
    require_tailscale: bool,

    /// Porta HTTP do viewer.
    #[arg(short, long, default_value_t = 8080)]
    port: u16,

    /// Bitrate do vídeo em kbps (cada espectador consome isso de upload).
    #[arg(short, long, default_value_t = 12000)]
    bitrate: u32,

    /// Quadros por segundo máximos.
    #[arg(short, long, default_value_t = 60)]
    fps: u32,

    /// Qualidade automática: ajusta bitrate e fps ao vivo pela rede de quem
    /// assiste, pelo encoder (GPU ou CPU) e pelo uso de CPU. Ignora -b/-f.
    #[arg(long)]
    auto_quality: bool,

    /// Perfil H.264: constrained-baseline (padrão, o único que o Firefox aceita
    /// no WebRTC), main ou high (só Chrome/Edge/Safari).
    #[arg(long, default_value = "constrained-baseline")]
    profile: String,

    /// Força um encoder específico do GStreamer (ex.: nvh264enc, x264enc).
    #[arg(long)]
    encoder: Option<String>,

    /// Número máximo de espectadores simultâneos (padrão: 4; com a jam ligada, 12).
    #[arg(long)]
    max_viewers: Option<usize>,

    /// Cria uma jam: todo mundo que entrar com o telinha (`--join`) compartilha
    /// a própria tela, e o link mostra todas as telas. Também dá para ligar
    /// e desligar durante a transmissão (comando `jam on|off`).
    #[arg(long)]
    jam: bool,

    /// Entra na jam deste link e compartilha a sua tela nela.
    #[arg(long, value_name = "LINK")]
    join: Option<String>,

    /// Seu nome na jam (padrão: o nome do computador).
    #[arg(long)]
    name: Option<String>,

    /// Com --join: id do navegador que pediu para entrar (link telinha://).
    /// A página dele esconde a sua tela e já está aberta.
    #[arg(long, hide = true, value_name = "ID")]
    viewer_id: Option<String>,

    /// Abre um link telinha://join?link=… (o botão "Compartilhar minha tela"
    /// da página da jam): pede confirmação e entra na jam.
    #[arg(long, value_name = "URL")]
    open_url: Option<String>,

    /// Jam: cada pessoa que for compartilhar espera você aceitar (comandos
    /// `accept <id>` / `deny <id>`; `approve on|off` muda ao vivo).
    #[arg(long)]
    jam_approve: bool,

    /// Jam: máximo de telas compartilhadas ao mesmo tempo (contando a sua).
    #[arg(long, default_value_t = 5)]
    max_presenters: usize,

    /// Monitor a capturar (Windows). No Linux a escolha é feita pelo seletor do sistema.
    #[arg(short, long, default_value_t = 0)]
    monitor: u32,

    /// Windows: identificador nativo do monitor (usado pelo aplicativo).
    #[arg(long)]
    monitor_handle: Option<u64>,

    /// Windows: API de captura. "auto" usa a Windows Graphics Capture quando o
    /// monitor está em HDR (a DXGI deixaria a imagem lavada) e a DXGI no resto.
    #[arg(long, default_value = "auto", value_parser = ["auto", "dxgi", "wgc"])]
    capture_api: String,

    /// Linux: ignora a tela salva e abre o seletor de novo.
    #[arg(long)]
    choose: bool,

    /// Transmite um padrão de teste em vez da tela.
    #[arg(long)]
    test: bool,

    /// Publica o link na internet por um túnel da Cloudflare (trycloudflare.com,
    /// sem conta): qualquer pessoa com o link assiste, sem estar na tailnet.
    /// O link leva uma chave aleatória. Requer o `cloudflared`.
    #[arg(long)]
    tunnel: bool,

    /// Transmite também o som dos apps, excluindo clientes conhecidos de
    /// chamada (Discord, Zoom, Teams, ...) e sem abrir o microfone.
    #[arg(short, long)]
    audio: bool,

    /// Outros apps cujo som não deve ir para a transmissão (trecho do
    /// nome, separados por vírgula). Ex.: --audio-exclude spotify,steam
    #[arg(long, value_delimiter = ',')]
    audio_exclude: Vec<String>,

    /// Apps cujo som entra mesmo sendo de chamada (nome exato, como aparece
    /// no evento @apps; separados por vírgula).
    #[arg(long, value_delimiter = ',')]
    audio_include: Vec<String>,
}

#[tokio::main(flavor = "multi_thread", worker_threads = 2)]
async fn main() -> Result<()> {
    let args = Args::parse();
    if let Some(url) = &args.open_url {
        return open_url::run(url);
    }
    // Poucas arenas de malloc: com dezenas de threads do GStreamer, o padrão
    // do glibc (8 × núcleos) infla a RAM sem ganho real.
    #[cfg(target_os = "linux")]
    unsafe {
        libc::mallopt(libc::M_ARENA_MAX, 2);
    }
    gst::init()?;
    // TLS do `--join` (wss:// pelo túnel da Cloudflare).
    let _ = rustls::crypto::ring::default_provider().install_default();
    audio_rules::init(&args.audio_exclude, &args.audio_include);
    anyhow::ensure!(!(args.jam && args.join.is_some()), "use --jam (criar uma jam) ou --join <link> (entrar), não os dois");
    let joining = args.join.clone();
    anyhow::ensure!(args.viewer_id.is_none() || joining.is_some(), "--viewer-id só vale com --join");

    let settings = capture::Settings {
        bitrate_kbps: args.bitrate,
        fps: args.fps,
        profile: args.profile.clone(),
        encoder: args.encoder.clone(),
        monitor: args.monitor,
        monitor_handle: args.monitor_handle,
        capture_api: args.capture_api.clone(),
        // A miniatura da grade da jam existe sempre, com o portão fechado: assim
        // ligar a jam no meio da transmissão já tem grade leve. Fechado, o
        // encoder dela nem inicia (nenhuma sessão de NVENC, por exemplo).
        thumbnail: true,
    };
    let encoder = capture::pick_encoder(settings.encoder.as_deref())?;
    // Na jam cada navegador é um participante; o padrão de 4 seria apertado.

    // Quem entra numa jam não escuta nada: só abre uma conexão de saída.
    // Os outros abrem a porta antes de pedir a tela, para falhar cedo se ela
    // estiver ocupada. No túnel o cloudflared faz o proxy para 127.0.0.1.
    let (listener, key, _tunnel, link) = if let Some(join) = &joining {
        jam::uplink_url(join)?;
        (None, None, None, join.trim().to_string())
    } else {
        let (bind, host) = match (args.tunnel, args.bind) {
            (true, bind) => (bind.unwrap_or(Ipv4Addr::LOCALHOST.into()), String::new()),
            (false, bind) => resolve_bind(bind, args.require_tailscale).await?,
        };
        let addr = SocketAddr::new(bind, args.port);
        let listener = tokio::net::TcpListener::bind(addr)
            .await
            .with_context(|| format!("não foi possível escutar em {addr}"))?;
        // O link sempre leva uma chave aleatória: sem ela, qualquer um na mesma
        // rede (ou na tailnet) que achasse a porta veria a tela. Só quem escuta
        // apenas nesta máquina (testes, 127.0.0.1) dispensa a chave.
        let key = (args.tunnel || !bind.is_loopback()).then(|| {
            rand::rng().sample_iter(rand::distr::Alphanumeric).take(20).map(char::from).collect::<String>()
        });
        let query = key.as_ref().map(|k| format!("/?k={k}")).unwrap_or_default();
        let (tunnel, link) = if args.tunnel {
            let (child, url) = start_tunnel(args.port).await?;
            (Some(child), format!("{url}{query}"))
        } else {
            (None, format!("http://{host}:{}{query}", args.port))
        };
        (Some(listener), key, tunnel, link)
    };

    #[cfg(target_os = "linux")]
    let (_capture, description) = if args.test {
        (None, capture::test_description(&encoder, &settings))
    } else {
        let cap = capture::portal::open(args.choose).await?;
        if let Some((w, h)) = cap.size {
            println!("Capturando {w}x{h}");
        }
        let desc = capture::pipeline_description(cap.fd, cap.node, &encoder, &settings);
        (Some(cap), desc)
    };
    #[cfg(target_os = "windows")]
    let description = if args.test {
        capture::test_description(&encoder, &settings)
    } else {
        capture::pipeline_description(&encoder, &settings)
    };

    // No Linux o som passa pela saída virtual do telinha, sem chamadas de voz
    // nem microfone; ela existe enquanto `_audio` viver.
    #[cfg(target_os = "linux")]
    let _audio = if args.audio && !args.test { Some(audio::start()?) } else { None };
    #[cfg(target_os = "linux")]
    let audio_source = if args.audio && args.test {
        Some("audiotestsrc is-live=true wave=ticks".into())
    } else { _audio.as_ref().map(|a| a.source_description()) };
    #[cfg(target_os = "windows")]
    let audio_source = args.audio.then(|| {
        if args.test { "audiotestsrc is-live=true wave=ticks".into() }
        else { windows_audio::source_description() }
    });
    let description = match audio_source {
        Some(source) => format!("{description} {}", capture::audio_description(&source)),
        None => description,
    };
    // STUN para quem está fora da tailnet descobrir nosso IP público: no túnel
    // e quando a jam em que entramos é pelo link público (https).
    let public = args.tunnel || joining.as_deref().is_some_and(|l| l.trim().starts_with("https://"));
    let streamer = Arc::new(Streamer::new(&description, public.then(|| STUN_SERVER.to_string()), args.fps)?);
    #[cfg(target_os = "windows")]
    let _audio = if args.audio && !args.test {
        Some(windows_audio::start(&streamer.pipeline)?)
    } else { None };
    capture::configure_encoder(&streamer.encoder, &settings);
    if let Some(low) = streamer.low_encoder() {
        capture::configure_encoder(low, &capture::thumbnail_settings(&settings));
    }
    watch_bus(&streamer.pipeline);

    // Liga uma vez para validar captura e encoder; sem espectadores, desliga sozinho.
    let generation = streamer.start()?;
    // Id deste telinha na jam: a página aberta por ele (`?local=`) esconde a
    // própria tela. Vindo do botão da página, é o id daquele navegador.
    let client: String = match args.viewer_id.as_deref().filter(|id| jam::valid_client(id)) {
        Some(id) => id.to_string(),
        None => rand::rng().sample_iter(rand::distr::Alphanumeric).take(16).map(char::from).collect(),
    };
    let name = args.name.clone().unwrap_or_else(jam::default_name);
    let publisher = Arc::new(publisher::Publisher::new(streamer.clone()));
    // Quem transmite sempre tem a sala: a jam pode ser ligada a qualquer momento.
    let room = joining.is_none().then(|| Arc::new(room::Room::new(args.max_presenters, server::viewer_limit(args.max_viewers, args.jam))));
    if let Some(room) = &room {
        room.set_approve(args.jam_approve);
        room.set_active(args.jam);
    }
    let watch_link = jam::with_param(&link, "local", &client);
    let app = Arc::new(server::App {
        streamer,
        max_viewers: args.max_viewers,
        key,
        tunnel: args.tunnel,
        viewers: viewers::Registry::default(),
        bitrate: AtomicU32::new(args.bitrate),
        auto: std::sync::atomic::AtomicBool::new(args.auto_quality),
        limits: auto_quality::limits_for(&encoder),
        shutdown: tokio::sync::watch::channel(false).0,
        room: room.clone(),
        jam_on: tokio::sync::watch::channel(args.jam).0,
        link: link.clone(),
        watch_link: watch_link.clone(),
        local_presenter: room.as_ref().map(|r| r.next_id()),
        uplink: joining.is_some().then(|| Arc::new(jam::Uplink::new(publisher.clone()))),
        #[cfg(target_os = "linux")]
        capture: std::sync::Mutex::new(_capture),
        #[cfg(target_os = "windows")]
        capture_api: args.capture_api.clone(),
    });
    stream::schedule_idle_stop(app.streamer.clone(), generation);

    println!(
        "Encoder: {encoder} · {} kbps · até {} fps · {}",
        args.bitrate,
        args.fps,
        if args.audio { "com áudio" } else { "sem áudio" }
    );
    if args.tunnel {
        println!("Túnel ativo: o link abre para qualquer pessoa na internet");
    }
    if let (Some(room), Some(id)) = (&room, app.local_presenter) {
        let info = room::PresenterInfo {
            name: name.clone(),
            os: jam::os_name().into(),
            client: client.clone(),
            audio: args.audio,
            version: env!("CARGO_PKG_VERSION").into(),
        };
        room.add_presenter(id, info, room::Link::Local(publisher.clone()), true).map_err(anyhow::Error::msg)?;
        if args.jam {
            println!("Jam criada: quem tiver o telinha entra com `telinha --join {link}`");
            println!("Link da jam (para assistir e para entrar): {link}");
            println!("Sua página (sem a sua tela): {watch_link}");
            println!("@jam {}", serde_json::json!({ "role": "host", "id": id, "link": link, "watch": watch_link }));
        } else {
            println!("Assista em: {link}");
        }
    }
    app.viewers.emit_viewers();
    app.viewers.emit_blocked();
    auto_quality::spawn_auto_quality(app.clone());
    console::spawn_console(app.clone(), tokio::runtime::Handle::current());

    if let Some(join) = joining {
        println!("Entrando na jam…");
        let result = tokio::select! {
            r = jam::run_uplink(app.clone(), join, name, client, args.audio, args.viewer_id.is_none()) => r,
            _ = shutdown_signal() => Ok(()),
        };
        app.shutdown.send_replace(true);
        app.streamer.shutdown();
        println!("\nEncerrado.");
        // Sai já: o runtime do tokio esperaria para sempre por uma consulta de
        // estatísticas (qualidade automática) presa num ramo já desmontado.
        let code = match result {
            Ok(()) => 0,
            Err(e) => {
                eprintln!("Error: {e:#}");
                1
            }
        };
        std::process::exit(code);
    }

    let router = server::router(app.clone());

    let shutdown_app = app.clone();
    let mut shutdown_rx = app.shutdown.subscribe();
    let listener = listener.expect("porta aberta");
    axum::serve(listener, router.into_make_service_with_connect_info::<SocketAddr>())
        .with_graceful_shutdown(async move {
            tokio::select! {
                _ = shutdown_signal() => {},
                _ = shutdown_rx.wait_for(|stopping| *stopping) => {},
            }
            // Na jam, cada conexão avisa que ela acabou ao ver este sinal.
            shutdown_app.shutdown.send_replace(true);
        })
        .await?;

    app.streamer.shutdown();
    println!("\nEncerrado.");
    Ok(())
}

/// Por padrão escuta só no Tailscale, para a tela não ficar exposta na LAN/internet.
async fn resolve_bind(explicit: Option<IpAddr>, require_tailscale: bool) -> Result<(IpAddr, String)> {
    if let Some(ip) = explicit {
        return Ok((ip, ip.to_string()));
    }
    let run = |args: &'static [&'static str]| async move {
        let out = tokio::process::Command::new("tailscale").args(args).output().await.ok()?;
        out.status.success().then(|| String::from_utf8_lossy(&out.stdout).into_owned())
    };
    let Some(ip) = run(&["ip", "-4"]).await.and_then(|s| s.lines().next()?.trim().parse().ok()) else {
        anyhow::ensure!(!require_tailscale, "Tailscale não encontrado ou desconectado. Conecte o Tailscale ou use a opção de link público.");
        eprintln!("aviso: Tailscale não encontrado, escutando em todas as interfaces");
        return Ok((IpAddr::V4(Ipv4Addr::UNSPECIFIED), "SEU-IP".into()));
    };
    let name = run(&["status", "--json"]).await.and_then(|s| {
        let v: serde_json::Value = serde_json::from_str(&s).ok()?;
        Some(v["Self"]["DNSName"].as_str()?.trim_end_matches('.').to_string())
    });
    Ok((ip, name.filter(|n| !n.is_empty()).unwrap_or_else(|| ip.to_string())))
}

/// Abre um Quick Tunnel da Cloudflare para a porta local. O link é aleatório,
/// não precisa de conta e deixa de existir quando o processo filho termina.
async fn start_tunnel(port: u16) -> Result<(tokio::process::Child, String)> {
    use tokio::io::{AsyncBufReadExt, BufReader};

    let mut cmd = tokio::process::Command::new("cloudflared");
    cmd.args(["tunnel", "--no-autoupdate", "--url", &format!("http://127.0.0.1:{port}")])
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .kill_on_drop(true);
    // Se o telinha morrer sem limpar (SIGKILL), o túnel cai junto.
    #[cfg(target_os = "linux")]
    unsafe {
        cmd.pre_exec(|| {
            libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGTERM);
            Ok(())
        });
    }
    let mut child = cmd
        .spawn()
        .context("não foi possível rodar o cloudflared; reinstale o telinha ou instale o cloudflared")?;

    // O cloudflared escreve tudo no stderr: primeiro o link, depois
    // "Registered tunnel connection" quando o túnel passa a aceitar acessos.
    let mut lines = BufReader::new(child.stderr.take().unwrap()).lines();
    let mut url = None;
    let mut last_error = String::new();
    let ready = tokio::time::timeout(std::time::Duration::from_secs(30), async {
        while let Ok(Some(line)) = lines.next_line().await {
            if url.is_none() {
                url = line
                    .split(|c: char| c.is_whitespace() || c == '|')
                    .find(|w| w.starts_with("https://") && w.ends_with(".trycloudflare.com"))
                    .map(str::to_string);
            }
            if line.contains(" ERR ") {
                last_error = line.split(" ERR ").nth(1).unwrap_or(&line).trim().to_string();
            }
            if url.is_some() && line.contains("Registered tunnel connection") {
                return true;
            }
        }
        false
    })
    .await;

    match (ready, url) {
        (Ok(true), Some(url)) => {
            // Continua lendo para o cloudflared não travar com o pipe cheio.
            tokio::spawn(async move { while let Ok(Some(_)) = lines.next_line().await {} });
            Ok((child, url))
        }
        _ => {
            let _ = child.start_kill();
            anyhow::bail!(
                "o túnel da Cloudflare não subiu: {}",
                if last_error.is_empty() { "sem resposta do cloudflared" } else { &last_error }
            );
        }
    }
}

/// Ctrl+C no terminal ou SIGTERM (o Caelestia para o processo assim).
async fn shutdown_signal() {
    #[cfg(unix)]
    {
        use tokio::signal::unix::{SignalKind, signal};
        let mut term = signal(SignalKind::terminate()).expect("SIGTERM");
        tokio::select! {
            _ = tokio::signal::ctrl_c() => {}
            _ = term.recv() => {}
        }
    }
    #[cfg(not(unix))]
    let _ = tokio::signal::ctrl_c().await;
}

fn watch_bus(pipeline: &gst::Pipeline) {
    let bus = pipeline.bus().unwrap();
    std::thread::spawn(move || {
        for msg in bus.iter_timed(gst::ClockTime::NONE) {
            match msg.view() {
                gst::MessageView::Error(err) => {
                    #[cfg(target_os = "windows")]
                    if windows_audio::handle_error(err.src()) { continue; }
                    eprintln!("erro no pipeline: {} ({:?})", err.error(), err.debug());
                    std::process::exit(1);
                }
                gst::MessageView::Eos(_) => {
                    eprintln!("a captura foi encerrada");
                    std::process::exit(0);
                }
                _ => {}
            }
        }
    });
}
