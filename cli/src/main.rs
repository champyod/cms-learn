use std::process::ExitCode;

fn main() -> ExitCode {
    if std::env::args().any(|arg| arg == "--help" || arg == "-h") {
        println!("cms-learn operator TUI; run it from the repository root launcher");
        return ExitCode::SUCCESS;
    }
    match cms_learn_cli::tui::run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("cms-learn: {error}");
            ExitCode::FAILURE
        }
    }
}
