pub struct Entry {
    pub number: usize,
    pub label: &'static str,
    pub description: &'static str,
    pub args: &'static [&'static str],
}

pub const ENTRIES: &[Entry] = &[
    Entry {
        number: 1,
        label: "Guided setup",
        description: "Configure domain, ports, exposure, secrets and backups",
        args: &["setup"],
    },
    Entry {
        number: 2,
        label: "Start stack",
        description: "Build images, migrate the database and start services",
        args: &["start"],
    },
    Entry {
        number: 3,
        label: "Stop stack",
        description: "Stop all cms-learn containers",
        args: &["stop"],
    },
    Entry {
        number: 4,
        label: "Restart stack",
        description: "Stop then start the stack",
        args: &["restart"],
    },
    Entry {
        number: 5,
        label: "Show status",
        description: "Health table, exposure mode and backup warning",
        args: &["status"],
    },
    Entry {
        number: 6,
        label: "Switch exposure",
        description: "Flip between private (maintenance) and public",
        args: &["exposure"],
    },
    Entry {
        number: 7,
        label: "Add user",
        description: "Create an admin, teacher or student account",
        args: &["user", "add"],
    },
    Entry {
        number: 8,
        label: "List users",
        description: "Show accounts from the running auth service",
        args: &["user", "list"],
    },
    Entry {
        number: 9,
        label: "Backups",
        description: "Configure, inspect or run offsite backups",
        args: &["backup"],
    },
    Entry {
        number: 10,
        label: "Upgrade",
        description: "Pull new images, migrate and restart",
        args: &["upgrade"],
    },
    Entry {
        number: 11,
        label: "Doctor",
        description: "Check Docker, cgroup v2, disk, ports and certificates",
        args: &["doctor"],
    },
    Entry {
        number: 12,
        label: "Logs",
        description: "Follow logs for one service or the whole stack",
        args: &["logs"],
    },
];

pub struct MenuState {
    selected: usize,
    digits: String,
}

impl Default for MenuState {
    fn default() -> Self {
        Self::new()
    }
}

impl MenuState {
    pub fn new() -> Self {
        Self {
            selected: 0,
            digits: String::new(),
        }
    }

    pub fn selected(&self) -> usize {
        self.selected
    }

    pub fn pending_digits(&self) -> &str {
        &self.digits
    }

    pub fn selected_entry(&self) -> &'static Entry {
        &ENTRIES[self.selected]
    }

    pub fn move_by(&mut self, delta: isize) {
        self.digits.clear();
        let len = ENTRIES.len() as isize;
        let next = (self.selected as isize + delta).rem_euclid(len);
        self.selected = next as usize;
    }

    pub fn clear_digits(&mut self) {
        self.digits.clear();
    }

    pub fn push_digit(&mut self, digit: u8) -> Option<usize> {
        if !digit.is_ascii_digit() {
            return None;
        }
        self.digits.push(char::from(digit));
        let exact = self.digits.parse::<usize>().ok();
        let has_longer = ENTRIES
            .iter()
            .any(|entry| {
                let text = entry.number.to_string();
                text.len() > self.digits.len() && text.starts_with(&self.digits)
            });
        let matches_exact = exact.is_some_and(|value| value >= 1 && value <= ENTRIES.len());
        if !has_longer && matches_exact {
            let value = exact.unwrap_or(1);
            self.digits.clear();
            self.selected = value - 1;
            return Some(self.selected);
        }
        if !has_longer {
            self.digits = self.digits.chars().last().map(String::from).unwrap_or_default();
        }
        None
    }

    pub fn confirm_pending(&mut self) -> Option<usize> {
        let value = self.digits.parse::<usize>().ok()?;
        if value == 0 || value > ENTRIES.len() {
            self.digits.clear();
            return None;
        }
        self.digits.clear();
        self.selected = value - 1;
        Some(self.selected)
    }
}

pub fn render(header: &str, state: &MenuState) -> String {
    let mut out = String::new();
    out.push_str("\x1b[2J\x1b[H");
    out.push_str("cms-learn operator console\n");
    out.push_str("=========================\n");
    out.push_str(header);
    out.push_str("\n\n");
    for (index, entry) in ENTRIES.iter().enumerate() {
        let marker = if index == state.selected() { ">" } else { " " };
        let highlight = if index == state.selected() { "\x1b[7m" } else { "" };
        let reset = if index == state.selected() { "\x1b[0m" } else { "" };
        out.push_str(&format!(
            "{marker} {highlight}{:>2}. {:<18}{reset} {}\n",
            entry.number, entry.label, entry.description
        ));
    }
    out.push_str("\nUse Up/Down or j/k, type a number and press Enter, Enter to run, q to quit.");
    if !state.pending_digits().is_empty() {
        out.push_str(&format!("\nNumber: {}\u{2588}", state.pending_digits()));
    }
    out
}

pub fn line_for_command(root: &str, args: &[&str]) -> Vec<String> {
    let mut line = vec![root.to_string()];
    line.extend(args.iter().map(|arg| (*arg).to_string()));
    line
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn menu_numbers_are_one_to_twelve() {
        let numbers: Vec<usize> = ENTRIES.iter().map(|entry| entry.number).collect();
        assert_eq!(numbers, (1..=12).collect::<Vec<usize>>());
    }

    #[test]
    fn single_digits_that_cannot_start_a_longer_number_run_at_once() {
        let mut state = MenuState::new();
        assert_eq!(state.push_digit(b'5'), Some(4));
        assert_eq!(state.selected_entry().number, 5);
        assert_eq!(state.selected_entry().label, "Show status");
    }

    #[test]
    fn ten_needs_two_digits_or_enter_after_one() {
        let mut state = MenuState::new();
        assert_eq!(state.push_digit(b'1'), None);
        assert_eq!(state.push_digit(b'0'), Some(9));
        assert_eq!(state.selected_entry().number, 10);
        assert_eq!(state.push_digit(b'1'), None);
        assert_eq!(state.confirm_pending(), Some(0));
        assert_eq!(state.selected_entry().number, 1);
    }

    #[test]
    fn arrows_wrap_around() {
        let mut state = MenuState::new();
        state.move_by(-1);
        assert_eq!(state.selected_entry().number, 12);
        state.move_by(1);
        assert_eq!(state.selected_entry().number, 1);
    }

    #[test]
    fn render_shows_header_and_selected_highlight() {
        let mut state = MenuState::new();
        state.push_digit(b'5');
        let screen = render("Exposure: private", &state);
        assert!(screen.contains("Exposure: private"));
        assert!(screen.contains("\x1b[7m 5. Show status"));
        assert!(screen.contains("Use Up/Down"));
    }

    #[test]
    fn command_line_keeps_the_launcher_and_arguments() {
        let line = line_for_command("/srv/cms-learn", &["user", "add"]);
        assert_eq!(line, vec!["/srv/cms-learn", "user", "add"]);
    }
}
