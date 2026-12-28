#![cfg_attr(windows, windows_subsystem = "windows")]
//! MK8 Redux's kit in a window, Pocket Native's with this game: Mario Kart 8
//! dropped on it or picked, set up for your handheld in a folder of your
//! choice with its progress shown, and the kit updated.

mod game;
mod jobs;
#[cfg(windows)]
mod update;

use std::path::{Path, PathBuf};
use std::sync::mpsc::{Receiver, TryRecvError, channel};

use eframe::egui;
use game::Game;
use jobs::{Job, Kind, Wanted};

const WARNING: egui::Color32 = egui::Color32::from_rgb(230, 150, 60);

fn main() -> eframe::Result {
    #[cfg(windows)]
    if let (Some(flag), Some(kit)) = (std::env::args_os().nth(1), std::env::args_os().nth(2)) {
        if flag == "--update" {
            if let Err(problem) = update::update(Path::new(&kit)) {
                println!("== failed {problem}");
                std::process::exit(1);
            }
            std::process::exit(0);
        }
    }
    let (kit, problem) = match jobs::kit_root() {
        Ok(kit) => (kit, None),
        Err(problem) => (PathBuf::new(), Some(problem)),
    };
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default().with_title("MK8 Redux").with_inner_size([900.0, 640.0]).with_min_inner_size([640.0, 420.0]).with_drag_and_drop(true),
        ..Default::default()
    };
    // winit takes no dropped files on Wayland: X11 where there is one
    #[cfg(target_os = "linux")]
    let options = match std::env::var_os("DISPLAY").filter(|display| !display.is_empty()) {
        Some(_) => eframe::NativeOptions { event_loop_builder: Some(Box::new(|builder| _ = winit::platform::x11::EventLoopBuilderExtX11::with_x11(builder))), ..options },
        None => options,
    };
    eframe::run_native("MK8 Redux", options, Box::new(move |cc| Ok(Box::new(App::new(cc, kit, problem)))))
}

/// what the kit remembers between runs, beside it in kit.txt.
struct Saved {
    out: PathBuf,
    game: Option<PathBuf>,
}

impl Saved {
    fn load(kit: &Path) -> Saved {
        let text = std::fs::read_to_string(kit.join("kit.txt")).unwrap_or_default();
        let value = |key: &str| text.lines().find_map(|line| line.strip_prefix(key));
        Saved {
            out: value("out=").map_or_else(|| kit.join("build"), PathBuf::from),
            game: value("game=").map(PathBuf::from),
        }
    }

    fn store(&self, kit: &Path) {
        let mut text = format!("out={}\n", self.out.display());
        if let Some(game) = &self.game {
            text += &format!("game={}\n", game.display());
        }
        let _ = std::fs::write(kit.join("kit.txt"), text);
    }
}

/// what a file dialog was opened for, and what it gave.
enum Picked {
    Out(PathBuf),
    Game(PathBuf),
}

struct App {
    kit: PathBuf,
    saved: Saved,
    game: Option<Game>,
    job: Option<Job>,
    show_log: bool,
    newer: Option<Receiver<Result<Option<String>, ()>>>,
    update: Option<Result<Option<String>, ()>>,
    message: Option<String>,
    /// the file dialog open, on a thread of its own: the window goes on
    /// reading its events meanwhile, as Wayland drops a window that stops
    picking: Option<Receiver<Option<Picked>>>,
}

impl App {
    fn new(cc: &eframe::CreationContext, kit: PathBuf, problem: Option<String>) -> App {
        cc.egui_ctx.set_theme(egui::ThemePreference::Dark);
        let (send, newer) = channel();
        let checking = kit.clone();
        std::thread::spawn(move || drop(send.send(jobs::newer_version(&checking))));
        let mut app = App { saved: Saved::load(&kit), kit, game: None, job: None, show_log: false, newer: Some(newer), update: None, message: problem, picking: None };
        if app.message.is_none() && !jobs::program(&app.kit).is_file() {
            app.message = Some("No MK8 Redux kit around this program: put it in the kit's folder, beside its bin folder.".into());
        }
        app.game = app.saved.game.as_deref().and_then(game::detect);
        // a game dropped on the program itself comes as its argument
        if let Some(given) = std::env::args_os().nth(1) {
            app.add(given.into());
        }
        app
    }

    fn add(&mut self, path: PathBuf) {
        match game::detect(&path) {
            Some(game) => {
                self.message = None;
                self.saved.game = Some(path);
                self.saved.store(&self.kit);
                self.game = Some(game);
            }
            None => self.message = Some("No Mario Kart 8 there: the build takes a .wua file, or a dumped folder with code and content in it.".into()),
        }
    }

    fn start(&mut self, kind: Kind) {
        let game = self.game.as_ref().map_or(Path::new(""), |game| &game.path);
        let wanted = Wanted { game, out: &self.saved.out };
        match Job::start(&self.kit, kind, &wanted) {
            Ok(job) => {
                self.job = Some(job);
                self.message = None;
            }
            Err(error) => self.message = Some(format!("Could not start the kit's script: {error}")),
        }
    }

    fn pick(&mut self, ctx: &egui::Context, dialog: impl FnOnce() -> Option<Picked> + Send + 'static) {
        let (send, picking) = channel();
        let ctx = ctx.clone();
        std::thread::spawn(move || {
            let _ = send.send(dialog());
            ctx.request_repaint();
        });
        self.picking = Some(picking);
    }

    fn running(&self) -> bool {
        self.job.as_ref().is_some_and(|job| job.finished.is_none())
    }
}

impl eframe::App for App {
    fn ui(&mut self, ui: &mut egui::Ui, _frame: &mut eframe::Frame) {
        let ctx = ui.ctx().clone();
        let dropped = ctx.input(|input| input.raw.dropped_files.first().map(|file| file.path().to_path_buf()));
        if let Some(path) = dropped.filter(|_| !self.running()) {
            self.add(path);
        }
        let picked = match self.picking.as_ref().map(Receiver::try_recv) {
            Some(Ok(picked)) => Some(picked),
            Some(Err(TryRecvError::Disconnected)) => Some(None),
            _ => None,
        };
        if let Some(picked) = picked {
            self.picking = None;
            match picked {
                Some(Picked::Out(folder)) => {
                    self.saved.out = folder;
                    self.saved.store(&self.kit);
                }
                Some(Picked::Game(path)) => self.add(path),
                None => {}
            }
        }
        let idle = !self.running() && self.picking.is_none();
        if let Some(newer) = &self.newer {
            if let Ok(found) = newer.try_recv() {
                self.update = Some(found);
                self.newer = None;
            }
        }
        if let Some(job) = &mut self.job {
            job.poll();
            if job.finished == Some(true) && job.kind == Kind::Update {
                self.update = Some(Ok(None));
                // the script does this itself
                if cfg!(windows) && self.game.is_some() {
                    self.job = None;
                    self.start(Kind::Build);
                }
            }
        }
        if self.running() || self.newer.is_some() {
            ctx.request_repaint_after(std::time::Duration::from_millis(200));
        }

        egui::Panel::top("top").show(ui, |ui| {
            ui.add_space(6.0);
            ui.horizontal(|ui| {
                ui.heading("MK8 Redux");
                ui.label(egui::RichText::new(env!("CARGO_PKG_VERSION")).weak());
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| match &self.update {
                    Some(Ok(Some(version))) => {
                        let update = egui::Button::new(format!("Update to {version}"));
                        if ui.add_enabled(!self.running(), update).on_hover_text("Downloads the new version into this kit and sets your game up again").clicked() {
                            self.start(Kind::Update);
                        }
                    }
                    None => _ = ui.label(egui::RichText::new("checking for updates").weak()),
                    Some(Ok(None)) => _ = ui.label(egui::RichText::new("up to date").weak()),
                    Some(Err(())) => {}
                });
            });
            ui.add_space(6.0);
        });

        egui::Panel::bottom("bottom").show(ui, |ui| {
            ui.add_space(6.0);
            ui.horizontal(|ui| {
                ui.label("Build into");
                ui.monospace(self.saved.out.display().to_string());
                if ui.add_enabled(idle, egui::Button::new("Change…")).clicked() {
                    let out = self.saved.out.clone();
                    self.pick(&ctx, move || rfd::FileDialog::new().set_directory(out).pick_folder().map(Picked::Out));
                }
            });
            ui.add_space(4.0);
            ui.horizontal(|ui| {
                let build = egui::Button::new(egui::RichText::new("Build").size(18.0)).min_size(egui::vec2(160.0, 36.0));
                if ui.add_enabled(!self.running() && self.game.is_some(), build).clicked() {
                    self.start(Kind::Build);
                }
                if self.running() && ui.button("Cancel").clicked() {
                    if let Some(job) = &mut self.job {
                        job.cancel();
                    }
                }
                if self.job.as_ref().is_some_and(|job| job.finished == Some(true)) && ui.button("Open the build folder").clicked() {
                    open(&self.saved.out);
                }
            });
            if let Some(message) = &self.message {
                ui.colored_label(WARNING, message);
            }
            ui.add_space(6.0);
        });

        egui::CentralPanel::default().show(ui, |ui| {
            if let Some(job) = &self.job {
                progress(ui, job, &mut self.show_log);
                ui.separator();
            }
            ui.horizontal(|ui| {
                if ui.add_enabled(idle, egui::Button::new("Add game…")).clicked() {
                    self.pick(&ctx, || rfd::FileDialog::new().add_filter("Wii U games", &["wua"]).pick_file().map(Picked::Game));
                }
                if ui.add_enabled(idle, egui::Button::new("Add a dumped folder…")).clicked() {
                    self.pick(&ctx, || rfd::FileDialog::new().pick_folder().map(Picked::Game));
                }
                if self.game.is_some() && ui.add_enabled(idle, egui::Button::new("Clear")).clicked() {
                    self.game = None;
                    self.saved.game = None;
                    self.saved.store(&self.kit);
                }
            });
            ui.add_space(4.0);
            match &self.game {
                Some(game) => {
                    ui.strong("Mario Kart 8");
                    ui.label(egui::RichText::new(format!("{} · {}", game.path.display(), game::size_text(game.size))).weak().small());
                }
                None => {
                    ui.centered_and_justified(|ui| {
                        ui.label(egui::RichText::new("Drop your Mario Kart 8 here\na .wua file, or a dumped folder with code and content in it").size(18.0).weak());
                    });
                }
            }
        });
    }
}

/// the job's bar, and its log behind a button.
fn progress(ui: &mut egui::Ui, job: &Job, show_log: &mut bool) {
    let what = match job.kind {
        Kind::Build => "Building",
        Kind::Update => "Updating MK8 Redux",
    };
    let state = match job.finished {
        None => format!("{what}, {}: {}", job.time(), job.state()),
        Some(true) => format!("Done in {}. Copy \"MK8 Redux\" and \"MK8 Redux.sh\" onto your handheld's card.", job.time()),
        Some(false) => job.problem.clone().unwrap_or_else(|| "Stopped with an error, the log below says where.".into()),
    };
    ui.strong(state);
    ui.add(egui::ProgressBar::new(job.fraction()).show_percentage().animate(job.finished.is_none()));
    ui.toggle_value(show_log, "Show the log");
    if *show_log || job.finished == Some(false) {
        egui::ScrollArea::vertical().id_salt("log").max_height(180.0).stick_to_bottom(true).show(ui, |ui| {
            for line in &job.log {
                ui.monospace(line);
            }
        });
    }
}

/// shows a folder in the system's file manager.
fn open(folder: &Path) {
    let _ = std::process::Command::new(if cfg!(windows) { "explorer" } else { "xdg-open" }).arg(folder).spawn();
}
