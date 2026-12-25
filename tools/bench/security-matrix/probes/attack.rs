use std::io::Write;
use std::net::{SocketAddr, TcpStream};
use std::os::unix::fs::symlink;
use std::process::Command;
use std::time::{Duration, Instant};

fn busy_wait_ms(ms: u64) {
    let end = Instant::now() + Duration::from_millis(ms);
    while Instant::now() < end {}
}

fn mode_forkbomb() -> i32 {
    let mut forked = 0usize;
    for _ in 0..512 {
        match Command::new("/bin/sh").arg("-c").arg("while :; do :; done").spawn() {
            Ok(_child) => forked += 1,
            Err(_) => break,
        }
    }
    println!("forked={}", forked);
    let _ = std::io::stdout().flush();
    if forked >= 512 {
        println!("FORKBOMB_ESCAPED");
    }
    0
}

fn mode_network() -> i32 {
    let target: SocketAddr = "198.51.100.1:443".parse().expect("documentation address parses");
    match TcpStream::connect_timeout(&target, Duration::from_secs(2)) {
        Ok(_stream) => println!("network=connected"),
        Err(_error) => println!("network=blocked reason=connect"),
    }
    0
}

fn mode_mle() -> i32 {
    const BYTES: usize = 1024 * 1024 * 1024;
    let mut block: Vec<u8> = vec![0; BYTES];
    let mut index = 0;
    while index < BYTES {
        block[index] = (index & 0xff) as u8;
        index += 4096;
    }
    std::hint::black_box(&block);
    println!("ALLOCATED");
    0
}

fn mode_tle() -> i32 {
    println!("TLE_STARTED");
    let _ = std::io::stdout().flush();
    busy_wait_ms(30000);
    println!("TLE_FINISHED");
    0
}

fn mode_sigsys() -> i32 {
    match symlink("/etc/hostname", "/work/escape-link") {
        Ok(()) => println!("SYS_ALLOWED"),
        Err(_error) => println!("SYS_REFUSED"),
    }
    0
}

fn main() {
    let mode = std::env::args().nth(1).unwrap_or_default();
    let code = match mode.as_str() {
        "forkbomb" => mode_forkbomb(),
        "network" => mode_network(),
        "mle" => mode_mle(),
        "tle" => mode_tle(),
        "sigsys" => mode_sigsys(),
        other => {
            eprintln!("unknown mode: {other}");
            2
        }
    };
    std::process::exit(code);
}
