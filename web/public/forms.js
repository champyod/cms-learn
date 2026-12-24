// Progressive enhancement for forms: confirmation before publishing, a visible busy state that
// keeps focus on the submit button, and one idempotency key per rendered form.
(() => {
  const FORM_SELECTOR = "form[data-confirm]";
  for (const form of document.querySelectorAll(FORM_SELECTOR)) {
    form.addEventListener("submit", (event) => {
      const message = form.dataset.confirm ?? "";
      if (message !== "" && !window.confirm(message)) {
        event.preventDefault();
      }
    });
  }

  const idempotencyField = (form) => {
    const field = form.querySelector('input[name="idempotency_key"]');
    return field instanceof HTMLInputElement ? field : null;
  };
  const ensureIdempotencyKey = (form) => {
    const field = idempotencyField(form);
    if (field === null || field.value !== "") return;
    if (typeof crypto !== "undefined" && typeof crypto.randomUUID === "function") {
      field.value = crypto.randomUUID();
      return;
    }
    field.value = "form-" + String(Date.now()) + "-" + String(Math.random()).slice(2);
  };

  const setBusy = (form, busy) => {
    const button = form.querySelector('button[type="submit"]');
    if (!(button instanceof HTMLButtonElement)) return;
    if (busy) {
      if (button.dataset.busy === "true") return;
      button.dataset.busy = "true";
      button.dataset.label = button.textContent ?? "";
      button.textContent = "Submitting...";
      button.setAttribute("aria-disabled", "true");
      button.setAttribute("aria-busy", "true");
      form.setAttribute("aria-busy", "true");
      return;
    }
    if (button.dataset.busy !== "true") return;
    button.dataset.busy = "false";
    button.textContent = button.dataset.label ?? "Submit";
    button.removeAttribute("aria-disabled");
    button.removeAttribute("aria-busy");
    form.removeAttribute("aria-busy");
  };

  const submissionForm = (target) =>
    target instanceof HTMLFormElement && target.classList.contains("submission-form")
      ? target
      : null;

  document.addEventListener("submit", (event) => {
    const form = submissionForm(event.target);
    if (form === null) return;
    const button = form.querySelector('button[type="submit"]');
    if (button instanceof HTMLButtonElement && button.dataset.busy === "true") {
      event.preventDefault();
      event.stopImmediatePropagation();
      return;
    }
    ensureIdempotencyKey(form);
    if (!event.defaultPrevented) {
      window.setTimeout(() => setBusy(form, true), 0);
    }
  });
  document.addEventListener("htmx:beforeRequest", (event) => {
    const form = submissionForm(event.target);
    if (form === null) return;
    ensureIdempotencyKey(form);
    setBusy(form, true);
  });
  document.addEventListener("htmx:afterRequest", (event) => {
    const form = submissionForm(event.target);
    if (form === null) return;
    setBusy(form, false);
    const xhr = event.detail && event.detail.xhr;
    const status = xhr ? xhr.status : 0;
    if (status >= 200 && status < 300) {
      const field = idempotencyField(form);
      if (field !== null) field.value = "";
    }
  });
})();
