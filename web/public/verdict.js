// The verdict panel is pushed by the gateway over SSE. Frames carry test data, never markup:
// every cell is written with textContent so the page keeps its strict CSP and escaping contract.
(() => {
  // Compiled EN/TH interface chrome only; content translations come from the task revision.
  const I18N = {
    en: {
      verdicts: {
        ok: "Accepted",
        wrong_answer: "Wrong answer",
        wrong_format: "Wrong output format",
        partially_correct: "Partially correct",
        failed: "Failed",
        check_failed: "Checker failed",
        time_limit_exceeded: "Time limit exceeded",
        memory_limit_exceeded: "Memory limit exceeded",
        runtime_error: "Runtime error",
        compilation_error: "Compilation error",
        output_limit_exceeded: "Output limit exceeded",
        security_violation: "Security violation",
        system_failed: "System failed",
        pending: "Waiting for judge",
      },
      states: {
        queued: "Queued for judging",
        running: "Judging in progress",
        finished: "Finished",
        failed: "Failed",
      },
      columns: ["Test", "Verdict", "Time (ms)", "Memory (KB)"],
      caption: "Verdict tests",
      testPrefix: "Test ",
      unknown: "Unknown result",
      connecting: "Connecting to the judge stream.",
      live: "Judge stream live.",
      reconnecting: "Judge stream reconnecting.",
      busy: "Judge stream is busy. Close another live stream and reload the page.",
      unavailable: "Judge stream is temporarily unavailable.",
    },
    th: {
      verdicts: {
        ok: "ผ่าน",
        wrong_answer: "คำตอบผิด",
        wrong_format: "รูปแบบคำตอบผิด",
        partially_correct: "ถูกบางส่วน",
        failed: "ไม่ผ่าน",
        check_failed: "ตัวตรวจล้มเหลว",
        time_limit_exceeded: "เกินเวลาจำกัด",
        memory_limit_exceeded: "เกินหน่วยความจำ",
        runtime_error: "ข้อผิดพลาดขณะรัน",
        compilation_error: "คอมไพล์ไม่ผ่าน",
        output_limit_exceeded: "เกินขนาดข้อมูลออก",
        security_violation: "ละเมิดความปลอดภัย",
        system_failed: "ระบบล้มเหลว",
        pending: "รอผลตรวจ",
      },
      states: {
        queued: "เข้าคิวตรวจ",
        running: "กำลังตรวจ",
        finished: "เสร็จแล้ว",
        failed: "ล้มเหลว",
      },
      columns: ["ชุดทดสอบ", "ผล", "เวลา (ms)", "หน่วยความจำ (KB)"],
      caption: "ผลตรวจรายกรณี",
      testPrefix: "ชุดที่ ",
      unknown: "ผลไม่ทราบ",
      connecting: "กำลังเชื่อมต่อผลตรวจ",
      live: "เชื่อมต่อผลตรวจแล้ว",
      reconnecting: "กำลังเชื่อมต่อผลตรวจใหม่",
      busy: "ผลตรวจไม่ว่าง ปิดหน้าต่างผลตรวจอื่นแล้วโหลดใหม่",
      unavailable: "ผลตรวจไม่พร้อมชั่วคราว",
    },
  };
  const connected = new WeakSet();

  const localeOf = (panel) => {
    const explicit = panel.dataset.locale;
    if (explicit === "th" || explicit === "en") return explicit;
    const lang = typeof document !== "undefined" && document.documentElement
      ? document.documentElement.lang
      : "";
    return typeof lang === "string" && lang.toLowerCase().startsWith("th") ? "th" : "en";
  };

  const labelFor = (table, value, fallback) => table[value] ?? fallback;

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
    const text = I18N[localeOf(panel)];
    let status = panel.querySelector("[data-verdict-status]");
    if (!status) {
      status = document.createElement("p");
      status.className = "opacity-70";
      status.setAttribute("data-verdict-status", "true");
      panel.appendChild(status);
    }
    status.textContent = text.connecting;
    events.addEventListener("open", () => {
      status.textContent = text.live;
    });

    let body = panel.querySelector("tbody");
    const cell = (value) => {
      const td = document.createElement("td");
      td.textContent = value;
      return td;
    };
    const ensureBody = () => {
      if (body !== null) return body;
      const table = document.createElement("table");
      table.className = "table w-full";
      const caption = document.createElement("caption");
      caption.textContent = text.caption;
      const head = document.createElement("thead");
      const headRow = document.createElement("tr");
      for (const label of text.columns) {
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
    const appendTest = (test) => {
      const row = document.createElement("tr");
      row.append(
        cell(text.testPrefix + String(test.index ?? "")),
        cell(labelFor(text.verdicts, String(test.verdict ?? ""), text.unknown)),
        cell(String(test.time_ms ?? "")),
        cell(String(test.memory_kb ?? "")),
      );
      ensureBody().appendChild(row);
    };

    events.addEventListener("snapshot", (event) => {
      let payload;
      try {
        payload = JSON.parse(event.data);
      } catch {
        return;
      }
      status.textContent = labelFor(text.states, String(payload.state ?? ""), text.live);
      const existing = panel.querySelector("tbody");
      if (existing !== null) existing.textContent = "";
      if (Array.isArray(payload.tests)) {
        for (const test of payload.tests) appendTest(test);
      }
    });

    events.addEventListener("test", (event) => {
      let payload;
      try {
        payload = JSON.parse(event.data);
      } catch {
        return;
      }
      const test = payload.test;
      if (!test) return;
      appendTest(test);
      status.textContent = text.live;
    });

    events.addEventListener("run", (event) => {
      let payload;
      try {
        payload = JSON.parse(event.data);
      } catch {
        return;
      }
      status.textContent = labelFor(text.states, String(payload.run_state ?? ""), text.unknown);
    });

    let probing = false;
    events.addEventListener("error", () => {
      status.textContent = text.reconnecting;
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
            status.textContent = response.status === 429 ? text.busy : text.unavailable;
          } else if (response.ok || response.status === 204) {
            status.textContent = text.reconnecting;
          }
        })
        .catch(() => {
          status.textContent = text.reconnecting;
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
