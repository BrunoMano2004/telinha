//! Quais fluxos de som do Windows entram na transmissão, sem depender do
//! Windows (testável em qualquer lugar).
//!
//! Cada fluxo é atribuído ao *app* que o toca: o processo da sessão de áudio e
//! os ancestrais que são o mesmo programa (mesma pasta do executável, ou o
//! WebView2, que é sempre do app que o hospeda). Quem abriu quem não importa:
//! o Chrome aberto por um link no Discord é filho dele no Windows, mas é outro
//! app. A regra (ligado, chamada) vale para o app, e a mesma atribuição
//! alimenta a lista da interface, então ela nunca diz "ligado" para algo que
//! não sai.
//!
//! O único limite que sobra é do próprio Windows: o loopback por processo só
//! sabe incluir um processo *com todos os descendentes*. Um fluxo cujo processo
//! tem um app desligado embaixo (ex.: o Discord aberto pelo processo do
//! Chrome que toca o som) não pode ser capturado sem levar o outro junto; ele
//! fica de fora e aparece como `held` na lista.
use std::collections::{HashMap, HashSet};

#[derive(Clone)]
pub struct Process {
    pub parent: u32,
    pub name: String,
}

/// Um app tocando som, como aparece na interface.
#[derive(Debug, PartialEq)]
pub struct App {
    /// Executável principal do app (ex.: "chrome.exe", "ms-teams.exe").
    pub name: String,
    /// A regra manda incluir.
    pub on: bool,
    /// É app de chamada (fora por padrão).
    pub voice: bool,
    /// Ligado, mas sem som: capturá-lo levaria junto um app desligado.
    pub held: bool,
}

pub struct Selection {
    /// Processos para capturar (cada um com seus descendentes).
    pub capture: HashSet<u32>,
    pub apps: Vec<App>,
}

/// O processo e seus ancestrais, do mais próximo ao mais distante.
fn chain(pid: u32, processes: &HashMap<u32, Process>) -> Vec<u32> {
    let mut seen = HashSet::new();
    let mut chain = Vec::new();
    let mut next = pid;
    while next != 0 && seen.insert(next) {
        let Some(p) = processes.get(&next) else { break };
        chain.push(next);
        next = p.parent;
    }
    chain
}

fn is_webview(name: &str) -> bool {
    name.eq_ignore_ascii_case("msedgewebview2.exe")
}

fn same_dir(a: &str, b: &str) -> bool {
    let clean = |s: &str| s.replace('/', "\\").trim_end_matches('\\').to_lowercase();
    clean(a) == clean(b)
}

struct Policy<'a, D> {
    processes: &'a HashMap<u32, Process>,
    image_dir: D,
    /// O telinha e o app dele (a janela da jam toca o som das outras telas).
    internal: HashSet<u32>,
    trees: HashMap<u32, Vec<u32>>,
}

impl<D: Fn(u32) -> Option<String>> Policy<'_, D> {
    /// `child` é parte do mesmo programa que `parent`?
    fn same_app(&self, child: u32, parent: u32) -> bool {
        let (c, p) = (&self.processes[&child], &self.processes[&parent]);
        if is_webview(&c.name) {
            return true;
        }
        match ((self.image_dir)(child), (self.image_dir)(parent)) {
            (Some(c), Some(p)) => same_dir(&c, &p),
            // Sem a pasta (processo elevado ou protegido): pelo nome.
            _ => c.name.eq_ignore_ascii_case(&p.name),
        }
    }

    /// Os processos do app de `pid`, dele até o principal.
    fn app_of(&self, pid: u32) -> Vec<u32> {
        let chain = &self.trees[&pid];
        let mut app = vec![chain[0]];
        for pair in chain.windows(2) {
            if !self.same_app(pair[0], pair[1]) {
                break;
            }
            app.push(pair[1]);
        }
        app
    }

    fn names(&self, app: &[u32]) -> Vec<&str> {
        app.iter().map(|p| self.processes[p].name.as_str()).collect()
    }

    /// (é do telinha?, entra?, é chamada?) para o app de `pid`.
    fn judge(&self, pid: u32, verdict: &impl Fn(&[&str]) -> (bool, bool)) -> (bool, bool, bool) {
        let app = self.app_of(pid);
        if app.iter().any(|p| self.internal.contains(p)) {
            return (true, false, false);
        }
        let (on, voice) = verdict(&self.names(&app));
        (false, on, voice)
    }
}

pub fn select(
    sessions: &HashSet<u32>,
    processes: &HashMap<u32, Process>,
    own_pid: u32,
    // Nomes dos processos de um app → (entra?, é chamada?).
    verdict: impl Fn(&[&str]) -> (bool, bool),
    // Pasta do executável de um processo, se der para saber.
    image_dir: impl Fn(u32) -> Option<String>,
) -> Selection {
    let app_pid = processes
        .get(&own_pid)
        .map(|p| p.parent)
        .filter(|parent| processes.get(parent).is_some_and(|p| p.name.to_lowercase().starts_with("telinha")));
    let policy = Policy {
        processes,
        image_dir,
        internal: [Some(own_pid), app_pid].into_iter().flatten().collect(),
        trees: processes.keys().map(|&pid| (pid, chain(pid, processes))).collect(),
    };

    let mut apps = Vec::new();
    let mut wanted = HashSet::new();
    let mut sessions: Vec<_> = sessions.iter().copied().filter(|p| processes.contains_key(p)).collect();
    sessions.sort_unstable();
    for pid in sessions {
        let (internal, on, voice) = policy.judge(pid, &verdict);
        if internal {
            continue;
        }
        // include-process-tree levaria junto todos os descendentes: se algum
        // for de um app desligado (ou do telinha), este fluxo não pode entrar.
        let held = on
            && policy.trees.iter().any(|(&other, tree)| {
                other != pid && tree.contains(&pid) && {
                    let (internal, on, _) = policy.judge(other, &verdict);
                    internal || !on
                }
            });
        if on && !held {
            wanted.insert(pid);
        }
        let app = policy.app_of(pid);
        let name = policy.processes[app.last().unwrap()].name.clone();
        apps.push(App { name, on, voice, held });
    }
    // Um ancestral capturado já traz os filhos; capturá-los de novo duplicaria o som.
    let capture = wanted
        .iter()
        .copied()
        .filter(|pid| !policy.trees[pid][1..].iter().any(|a| wanted.contains(a)))
        .collect();
    Selection { capture, apps }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tree(list: &[(u32, u32, &str)]) -> HashMap<u32, Process> {
        list.iter().map(|&(pid, parent, name)| (pid, Process { parent, name: name.into() })).collect()
    }

    fn calls(names: &[&str]) -> (bool, bool) {
        let voice = names.iter().any(|n| ["discord", "teams"].iter().any(|c| n.to_lowercase().contains(c)));
        (!voice, voice)
    }

    const DISCORD: &str = r"C:\Users\a\AppData\Local\Discord\app-1.0.9";
    const CHROME: &str = r"C:\Program Files\Google\Chrome\Application";

    /// O caso real: o Chrome foi aberto por um link no Discord (é filho dele
    /// no Windows). O som do Chrome entra; o do Discord e o de um ajudante do
    /// Discord com outro nome, não.
    #[test]
    fn an_app_opened_by_a_call_is_not_part_of_it() {
        let processes = tree(&[
            (1, 0, "explorer.exe"),
            (2, 1, "Discord.exe"),
            (3, 2, "chrome.exe"),
            (4, 3, "chrome.exe"),
            (5, 2, "voicehelper.exe"),
        ]);
        let dirs = |pid| match pid {
            2 | 5 => Some(DISCORD.to_lowercase()),
            3 | 4 => Some(CHROME.into()),
            _ => Some(r"C:\Windows".into()),
        };
        let s = select(&HashSet::from([2, 4, 5]), &processes, 99, calls, dirs);
        assert_eq!(s.capture, HashSet::from([4]));
        let app = |name: &str, on, voice| App { name: name.into(), on, voice, held: false };
        assert_eq!(
            s.apps,
            [app("Discord.exe", false, true), app("chrome.exe", true, false), app("Discord.exe", false, true)]
        );
    }

    /// Teams e WhatsApp tocam a voz pelo WebView2: ele é do app que o abriu.
    /// A janela da jam (WebView2 do app do Telinha) nem aparece.
    #[test]
    fn webview_belongs_to_its_host() {
        let processes = tree(&[
            (1, 0, "explorer.exe"),
            (2, 1, "ms-teams.exe"),
            (3, 2, "msedgewebview2.exe"),
            (4, 3, "msedgewebview2.exe"),
            (5, 1, "Telinha Desktop.exe"),
            (6, 5, "telinha.exe"),
            (7, 5, "msedgewebview2.exe"),
            (8, 1, "outroapp.exe"),
            (9, 8, "msedgewebview2.exe"),
        ]);
        let dirs = |pid: u32| Some(format!(r"C:\app{pid}"));
        let s = select(&HashSet::from([4, 7, 8, 9]), &processes, 6, calls, dirs);
        assert_eq!(s.capture, HashSet::from([8]));
        let names: Vec<_> = s.apps.iter().map(|a| (a.name.as_str(), a.on)).collect();
        assert_eq!(names, [("ms-teams.exe", false), ("outroapp.exe", true), ("outroapp.exe", true)]);
    }

    /// O Discord aberto pelo próprio processo que toca o som do Chrome: não dá
    /// para separar no Windows, então o Chrome fica de fora e avisa. Se quem
    /// toca é o processo de áudio do Chrome (o normal), não há problema.
    #[test]
    fn a_call_below_the_playing_process_holds_it() {
        let processes = tree(&[(1, 0, "explorer.exe"), (2, 1, "chrome.exe"), (3, 2, "Discord.exe"), (4, 2, "chrome.exe")]);
        let dirs = |pid| Some(match pid { 1 => r"C:\Windows", 3 => DISCORD, _ => CHROME }.to_string());
        let s = select(&HashSet::from([2]), &processes, 99, calls, dirs);
        assert!(s.capture.is_empty());
        assert_eq!(s.apps, [App { name: "chrome.exe".into(), on: true, voice: false, held: true }]);
        let s = select(&HashSet::from([4]), &processes, 99, calls, dirs);
        assert_eq!(s.capture, HashSet::from([4]));
    }

    /// Sem saber a pasta (processo elevado), o mesmo nome é o mesmo app.
    #[test]
    fn without_dirs_same_name_is_same_app() {
        let processes = tree(&[(1, 0, "explorer.exe"), (2, 1, "Discord.exe"), (3, 2, "Discord.exe"), (4, 2, "chrome.exe")]);
        let s = select(&HashSet::from([3, 4]), &processes, 99, calls, |_| None);
        assert_eq!(s.capture, HashSet::from([4]));
        assert!(s.apps.iter().any(|a| a.name == "Discord.exe" && !a.on));
    }

    #[test]
    fn tolerates_missing_parents_and_process_tree_cycles() {
        let processes = tree(&[(1, 2, "app.exe"), (2, 1, "helper.exe"), (3, 99, "music.exe")]);
        let s = select(&HashSet::from([1, 2, 3, 7]), &processes, 42, |_| (true, false), |_| None);
        // 1 e 2 são ancestrais um do outro: nenhum pode ir sem o outro.
        assert_eq!(s.capture, HashSet::from([3]));
    }
}
