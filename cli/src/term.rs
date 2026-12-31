use std::io;
use std::process::{Command, Stdio};

pub struct RawMode {
    saved: String,
    active: bool,
}

impl RawMode {
    pub fn enter() -> io::Result<Self> {
        let saved = stty_output(&["-g"])?;
        stty("stty", &["-icanon", "-echo", "min", "1", "time", "0"])?;
        Ok(Self {
            saved,
            active: true,
        })
    }

    pub fn leave(&mut self) -> io::Result<()> {
        if self.active {
            stty("stty", &[self.saved.as_str()])?;
            self.active = false;
        }
        Ok(())
    }

    pub fn reenter(&mut self) -> io::Result<()> {
        if !self.active {
            stty("stty", &["-icanon", "-echo", "min", "1", "time", "0"])?;
            self.active = true;
        }
        Ok(())
    }
}

impl Drop for RawMode {
    fn drop(&mut self) {
        let _ = self.leave();
    }
}

fn stty_output(args: &[&str]) -> io::Result<String> {
    let output = Command::new("stty")
        .args(args)
        .stdin(Stdio::inherit())
        .stderr(Stdio::inherit())
        .output()?;
    if !output.status.success() {
        return Err(io::Error::new(io::ErrorKind::Other, "stty failed"));
    }
    Ok(String::from_utf8_lossy(&output.stdout).trim().to_string())
}

fn stty(program: &str, args: &[&str]) -> io::Result<()> {
    let status = Command::new(program)
        .args(args)
        .stdin(Stdio::inherit())
        .stdout(Stdio::null())
        .stderr(Stdio::inherit())
        .status()?;
    if !status.success() {
        return Err(io::Error::new(io::ErrorKind::Other, "stty failed"));
    }
    Ok(())
}
