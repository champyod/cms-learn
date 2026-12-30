use std::env;
use std::io::{self, IsTerminal, Read, Write};
use std::path::PathBuf;
use std::process::Command;

use crate::menu::{render, MenuState, ENTRIES};
use crate::term::RawMode;

fn root() -> PathBuf {
    env::var_os("CMS_LEARN_ROOT")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("."))
}

fn header() -> String {
    env::var("CMS_LEARN_HEADER")
        .unwrap_or_else(|_| "cms-learn production console — select an action".to_string())
}

fn run_entry(root: &PathBuf, index: usize) -> io::Result<()> {
    let entry = &ENTRIES[index];
    let launcher = root.join("cms-learn");
    let status = Command::new(launcher).args(entry.args).status()?;
    if !status.success() {
        println!("\n{} exited with {}", entry.label, status);
    }
    Ok(())
}

fn read_line() -> io::Result<String> {
    let mut line = String::new();
    io::stdin().read_line(&mut line)?;
    Ok(line)
}

fn run_interactive() -> io::Result<()> {
    let root = root();
    let mut state = MenuState::new();
    let mut raw = match RawMode::enter() {
        Ok(mode) => mode,
        Err(_) => return run_line_menu(&root),
    };
    let mut stdout = io::stdout();
    loop {
        write!(stdout, "{}", render(&header(), &state))?;
        stdout.flush()?;
        let key = read_key()?;
        let selected = match key {
            Key::Up => {
                state.move_by(-1);
                None
            }
            Key::Down => {
                state.move_by(1);
                None
            }
            Key::Digit(digit) => state.push_digit(digit),
            Key::Enter => state.confirm_pending().or(Some(state.selected())),
            Key::Escape => {
                state.clear_digits();
                None
            }
            Key::Quit => return Ok(()),
            Key::Other(byte) => match byte {
                b'j' => {
                    state.move_by(1);
                    None
                }
                b'k' => {
                    state.move_by(-1);
                    None
                }
                b'\x7f' | b'\x08' => {
                    state.clear_digits();
                    None
                }
                _ => None,
            },
        };
        if let Some(index) = selected {
            raw.leave()?;
            run_entry(&root, index)?;
            println!("\nPress Enter to return to the menu...");
            let _ = read_line()?;
            raw.reenter()?;
        }
    }
}

fn run_line_menu(root: &PathBuf) -> io::Result<()> {
    let state = MenuState::new();
    print!("{}", render(&header(), &state));
    io::stdout().flush()?;
    let mut line = String::new();
    io::stdin().read_line(&mut line)?;
    let choice = line.trim();
    if choice.eq_ignore_ascii_case("q") {
        return Ok(());
    }
    if let Ok(number) = choice.parse::<usize>() {
        if number >= 1 && number <= ENTRIES.len() {
            return run_entry(root, number - 1);
        }
    }
    Ok(())
}

enum Key {
    Up,
    Down,
    Enter,
    Escape,
    Quit,
    Digit(u8),
    Other(u8),
}

fn read_key() -> io::Result<Key> {
    let mut byte = [0u8; 1];
    io::stdin().read_exact(&mut byte)?;
    match byte[0] {
        b'\n' | b'\r' => Ok(Key::Enter),
        b'q' | b'Q' => Ok(Key::Quit),
        0x1b => {
            let mut follow = [0u8; 2];
            if io::stdin().read_exact(&mut follow).is_ok() && follow[0] == b'[' {
                return Ok(match follow[1] {
                    b'A' => Key::Up,
                    b'B' => Key::Down,
                    _ => Key::Escape,
                });
            }
            Ok(Key::Escape)
        }
        digit if digit.is_ascii_digit() => Ok(Key::Digit(digit)),
        other => Ok(Key::Other(other)),
    }
}

pub fn run() -> io::Result<()> {
    if !io::stdin().is_terminal() || !io::stdout().is_terminal() {
        let root = root();
        return run_line_menu(&root);
    }
    run_interactive()
}
