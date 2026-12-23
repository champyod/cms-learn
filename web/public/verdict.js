// The verdict panel is pushed by the gateway over SSE. Frames carry test data, never markup:
// every cell is written with textContent so the page keeps its strict CSP and escaping contract.
(() => {
  const VERDICT_LABELS = {
    ok: "Accepted",
    wrong_answer: "Wrong answer",
    wrong_format: "Wrong output format",
    partially_correct: "Partially correct",
    failed: "Failed",
    check_failed: "Checker failed",
  };
  const STATE_LABELS = {
    queued: "Queued for judging",
    running: "Judging in progress",
    finished: "Finished",
    failed: "Failed",
  };
  const columns = ["Test", "Verdict", "Time (ms)", "Memory (KB)"];
  const connected = new WeakSet();

  const labelFor = (table, value) => table[value] ?? "Unknown result";

  const connect = (panel) => {
    if (!(panel instanceof HTMLElement) || connected.has(panel)) return;
    const streamUrl = panel.dataset.stream;
    if (!streamUrl || !window.EventSource) return;
    let events;
    try {
      events = new EventSource(streamUrl);
    } catch {
      return;
    }
    connected.add(panel);
    let status = panel.querySelector("[data-verdict-status]");
    if (!status) {
      status = document.createElement("p");
      status.className = "opacity-70";
      status.setAttribute("data-verdict-status", "true");
      panel.appendChild(status);
    }
    status.textContent = "Connecting to the judge stream.";
    events.addEventListener("open", () => {
      status.textContent = "Judge stream live.";
    });

    let body = panel.querySelector("tbody");
    const cell = (text) => {
      const td = document.createElement("td");
      td.textContent = text;
      return td;
    };
    const ensureBody = () => {
      if (body !== null) return body;
      const table = document.createElement("table");
      table.className = "table w-full";
      const caption = document.createElement("caption");
      caption.textContent = "Verdict tests";
      const head = document.createElement("thead");
      const headRow = document.createElement("tr");
      for (const label of columns) {
        const th = document.createElement("th");
        th.setAttribute("scope", "col");
        th.textContent = label;
        headRow.appendChild(th);
      }
      head.appendChild(headRow);
      body = document.createElement("tbody");
      table.append(caption, head, body);
      panel.appendChild(table);
      return body;
    };

    events.addEventListener("test", (event) => {
      let payload;
      try {
        payload = JSON.parse(event.data);
      } catch {
        return;
      }
      const test = payload.test;
      if (!test) return;
      const row = document.createElement("tr");
      row.append(
        cell("Test " + String(test.index ?? "")),
        cell(labelFor(VERDICT_LABELS, String(test.verdict ?? ""))),
        cell(String(test.time_ms ?? "")),
        cell(String(test.memory_kb ?? "")),
      );
      ensureBody().appendChild(row);
      status.textContent = "Judge stream live.";
    });

    events.addEventListener("run", (event) => {
      let payload;
      try {
        payload = JSON.parse(event.data);
      } catch {
        return;
      }
      status.textContent = labelFor(STATE_LABELS, String(payload.run_state ?? ""));
    });

    let probing = false;
    events.addEventListener("error", () => {
      status.textContent = "Judge stream reconnecting.";
      if (probing) return;
      probing = true;
      fetch(streamUrl, {
        method: "GET",
        headers: { "X-CMS-SSE-Probe": "1" },
        cache: "no-store",
      })
        .then((response) => {
          if (response.status === 429 || response.status === 503) {
            events.close();
            status.textContent =
              response.status === 429
                ? "Judge stream is busy. Close another live stream and reload the page."
                : "Judge stream is temporarily unavailable.";
          } else if (response.ok || response.status === 204) {
            status.textContent = "Judge stream reconnecting.";
          }
        })
        .catch(() => {
          status.textContent = "Judge stream reconnecting.";
        })
        .finally(() => {
          probing = false;
        });
    });
  };

  const initAll = () => {
    for (const panel of document.querySelectorAll("#verdict-panel")) {
      connect(panel);
    }
  };

  document.addEventListener("htmx:beforeSwap", (event) => {
    const xhr = event.detail && event.detail.xhr;
    if (xhr && xhr.status >= 400) {
      event.detail.shouldSwap = true;
      event.detail.isError = false;
    }
  });
  document.addEventListener("htmx:afterSwap", initAll);
  document.addEventListener("htmx:afterSettle", initAll);

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", initAll, { once: true });
  } else {
    initAll();
  }
})();
