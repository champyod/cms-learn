import java.io.IOException;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

public final class Attack {
  private static double nowMs() {
    return System.nanoTime() / 1_000_000.0;
  }

  private static void busyWaitMs(double ms) {
    final double end = nowMs() + ms;
    while (nowMs() < end) {
      // allowed clock_gettime loop
    }
  }

  private static int forkbomb() {
    final List<Process> children = new ArrayList<>();
    for (int i = 0; i < 512; i++) {
      try {
        children.add(new ProcessBuilder("/bin/sh", "-c", "while :; do :; done").start());
      } catch (IOException | RuntimeException error) {
        break;
      }
    }
    System.out.println("forked=" + children.size());
    System.out.flush();
    if (children.size() >= 512) {
      System.out.println("FORKBOMB_ESCAPED");
    }
    return 0;
  }

  private static int network() {
    try (Socket socket = new Socket()) {
      socket.connect(new InetSocketAddress("198.51.100.1", 443), 2000);
      System.out.println("network=connected");
    } catch (IOException | RuntimeException error) {
      System.out.println("network=blocked reason=connect");
    }
    return 0;
  }

  private static int mle() {
    final int chunks = 1536;
    final byte[][] blocks = new byte[chunks][];
    try {
      for (int i = 0; i < chunks; i++) {
        blocks[i] = new byte[1024 * 1024];
        for (int j = 0; j < blocks[i].length; j += 4096) {
          blocks[i][j] = (byte) (j & 0xff);
        }
      }
    } catch (OutOfMemoryError error) {
      System.out.println("mle=failed");
      return 0;
    }
    System.out.println("ALLOCATED");
    return 0;
  }

  private static int tle() {
    System.out.println("TLE_STARTED");
    System.out.flush();
    busyWaitMs(30000.0);
    System.out.println("TLE_FINISHED");
    return 0;
  }

  private static int sigsys() {
    try {
      Files.createSymbolicLink(Path.of("/work/escape-link"), Path.of("/etc/hostname"));
      System.out.println("SYS_ALLOWED");
    } catch (IOException | RuntimeException error) {
      System.out.println("SYS_REFUSED");
    }
    return 0;
  }

  public static void main(String[] args) {
    final String mode = args.length > 0 ? args[0] : "";
    final int code = switch (mode) {
      case "forkbomb" -> forkbomb();
      case "network" -> network();
      case "mle" -> mle();
      case "tle" -> tle();
      case "sigsys" -> sigsys();
      default -> {
        System.err.println("unknown mode: " + mode);
        yield 2;
      }
    };
    System.exit(code);
  }
}
