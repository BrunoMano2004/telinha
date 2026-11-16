//! Comandos pelo stdin (terminal, card do Caelestia, app do Windows) e a
//! troca de tela ao vivo.

use crate::server::App;
use crate::{audio_rules, auto_quality, capture};
use gstreamer as gst;
use gstreamer::prelude::*;
use std::sync::Arc;
use std::sync::atomic::Ordering;

/// Comandos pelo stdin (terminal, card do Caelestia ou app do Windows):
///   q · k · s · b <kbps> · quality <kbps> <fps> · kick <id> · block <id>
///   unblock <chave> · screen [monitor] · app on|off <nome>
///   jam on|off · share on|off · stop-share <id> · lock on|off
pub(crate) fn spawn_console(app: Arc<App>, rt: tokio::runtime::Handle) {
    if app.uplink.is_some() {
        println!("Comandos: quality · share on|off · screen · s · q (sair)");
    } else {
        println!("Comandos: quality <kbps> <fps> · kick/block <id> · jam on|off · approve on|off · accept/deny <id> · stop-share <id> · lock on|off · screen · s · q (sair)");
    }
    std::thread::spawn(move || {
        // Fechar sessões da jam agenda tarefas no tokio.
        let _rt = rt.enter();
        for line in std::io::stdin().lines().map_while(Result::ok) {
            let line = line.trim();
            let (cmd, rest) = line.split_once(char::is_whitespace).unwrap_or((line, ""));
            let rest = rest.trim();
            let num = |s: &str| s.parse::<u64>().ok();
            match cmd {
                "q" => { app.shutdown.send_replace(true); break; }
                "k" => app.streamer.request_keyframe(),
                "stats" => {
                    for stats in app.streamer.viewer_stats() {
                        for (_, value) in stats.iter() {
                            if let Ok(s) = value.get::<gst::Structure>() {
                                println!("{s}");
                            }
                        }
                    }
                }
                "s" => println!(
                    "{} espectador(es) · {} kbps · até {} fps",
                    app.streamer.viewer_count(),
                    app.bitrate.load(Ordering::Relaxed),
                    app.streamer.max_fps()
                ),
                "quality" if rest == "auto" => {
                    app.auto.store(true, Ordering::Relaxed);
                    println!("qualidade → automática");
                }
                "b" | "quality" => {
                    let mut parts = rest.split_whitespace().map(num);
                    let kbps = parts.next().flatten().map(|v| v as u32);
                    let fps = parts.next().flatten().map(|v| v as u32).unwrap_or(app.streamer.max_fps());
                    match kbps {
                        Some(kbps) if (500..=100_000).contains(&kbps) && (1..=240).contains(&fps) => {
                            app.auto.store(false, Ordering::Relaxed);
                            app.bitrate.store(kbps, Ordering::Relaxed);
                            app.streamer.set_quality(kbps, fps);
                            auto_quality::emit_quality(false, kbps, fps, "escolhida");
                            println!("qualidade → {kbps} kbps · até {fps} fps");
                        }
                        _ => println!("uso: quality auto | quality <kbps 500-100000> <fps 1-240>"),
                    }
                }
                "kick" | "block" => match num(rest) {
                    Some(id) => {
                        let name = app.viewers.name(id).unwrap_or_default();
                        let done = if cmd == "kick" { app.viewers.kick(id) } else { app.viewers.block(id) };
                        if done {
                            println!("{} #{id} {name}", if cmd == "kick" { "expulso" } else { "bloqueado" });
                        } else {
                            println!("espectador #{id} não encontrado");
                        }
                    }
                    None => println!("uso: {cmd} <id>"),
                },
                "unblock" => {
                    if !app.viewers.unblock(rest) {
                        println!("bloqueio {rest} não encontrado");
                    }
                }
                "app" => match rest.split_once(char::is_whitespace) {
                    Some(("on", name)) | Some(("off", name)) if !name.trim().is_empty() => {
                        let on = rest.starts_with("on");
                        audio_rules::set(name.trim(), on);
                        println!("som: {} {}", if on { "+" } else { "-" }, name.trim());
                    }
                    _ => println!("uso: app on|off <nome>"),
                },
                "screen" => switch_screen(&app, &rt, rest),
                "share" if rest == "on" || rest == "off" => {
                    let on = rest == "on";
                    if let Some(uplink) = &app.uplink {
                        uplink.set_sharing(on);
                    } else if let (Some(room), Some(id)) = (&app.room, app.local_presenter) {
                        room.set_sharing(id, on);
                        println!("@share {rest}");
                    } else {
                        println!("share só vale numa jam");
                    }
                }
                "stop-share" => match (&app.room, num(rest)) {
                    (Some(room), Some(id)) => {
                        let name = room.presenter_name(id).unwrap_or_default();
                        if room.stop_share(id) {
                            println!("compartilhamento parado: #{id} {name}");
                        } else {
                            println!("tela #{id} não encontrada");
                        }
                    }
                    _ => println!("uso (anfitrião da jam): stop-share <id>"),
                },
                "jam" if app.room.is_some() && (rest == "on" || rest == "off") => app.set_jam(rest == "on"),
                "approve" if app.room.is_some() && (rest == "on" || rest == "off") => {
                    app.room.as_ref().unwrap().set_approve(rest == "on");
                    println!("jam: {}", if rest == "on" { "cada tela nova espera você aceitar" } else { "quem entrar compartilha na hora" });
                }
                "accept" | "deny" => match (&app.room, num(rest)) {
                    (Some(room), Some(id)) => {
                        let name = room.request_name(id).unwrap_or_default();
                        if room.decide(id, cmd == "accept") {
                            println!("{} #{id} {name}", if cmd == "accept" { "tela aceita:" } else { "tela recusada:" });
                        } else {
                            println!("pedido #{id} não encontrado");
                        }
                    }
                    _ => println!("uso (anfitrião da jam): {cmd} <id>"),
                },
                "lock" if app.room.is_some() && (rest == "on" || rest == "off") => {
                    app.room.as_ref().unwrap().set_locked(rest == "on");
                    println!("jam {}", if rest == "on" { "trancada: ninguém novo entra" } else { "aberta" });
                }
                "" => {}
                _ => println!("comandos: b · quality · kick · block · unblock · screen · app · jam · approve · accept · deny · share · stop-share · lock · s · q"),
            }
        }
    });
}

/// Linux: abre o seletor do portal de novo e passa a capturar o que for
/// escolhido. Quem está assistindo continua conectado.
#[cfg(target_os = "linux")]
fn switch_screen(app: &Arc<App>, rt: &tokio::runtime::Handle, _arg: &str) {
    let app = app.clone();
    rt.spawn(async move {
        println!("@screen choosing");
        let cap = match capture::portal::open(true).await {
            Ok(cap) => cap,
            Err(e) => {
                println!("@screen cancelled");
                eprintln!("aviso: a tela não foi trocada: {e:#}");
                return;
            }
        };
        let (fd, node, size) = (cap.fd, cap.node, cap.size);
        let result = app.streamer.replace_screen(|screen| {
            screen.set_property("fd", fd);
            screen.set_property("path", node.to_string());
        });
        match result {
            Ok(()) => {
                // A sessão anterior do portal só fecha depois da troca.
                *app.capture.lock().unwrap() = Some(cap);
                if let Some((w, h)) = size {
                    println!("Capturando {w}x{h}");
                }
                println!("@screen switched");
            }
            Err(e) => {
                println!("@screen cancelled");
                eprintln!("aviso: a tela não foi trocada: {e:#}");
            }
        }
    });
}

/// Windows: `screen <monitor-handle>` passa a capturar outro monitor.
#[cfg(target_os = "windows")]
fn switch_screen(app: &Arc<App>, _rt: &tokio::runtime::Handle, arg: &str) {
    let Ok(handle) = arg.parse::<u64>() else {
        println!("uso: screen <monitor-handle>");
        return;
    };
    // Cada monitor pode estar ou não em HDR: a API de captura é escolhida de novo.
    let api = capture::capture_api(&app.capture_api, Some(handle), 0);
    match app.streamer.replace_screen(|screen| {
        screen.set_property("monitor-handle", handle);
        screen.set_property_from_str("capture-api", api);
    }) {
        Ok(()) => println!("@screen switched"),
        Err(e) => {
            println!("@screen cancelled");
            eprintln!("aviso: o monitor não foi trocado: {e:#}");
        }
    }
}
