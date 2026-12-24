// Passkey sign-in: asks the gateway for a challenge, calls the browser WebAuthn API, and posts the
// credential back. No inline script is needed, so the page keeps script-src 'self'.
(() => {
  const button = document.querySelector("[data-passkey]");
  if (!(button instanceof HTMLButtonElement)) return;

  const message = document.getElementById("passkey-error");
  const showError = (text) => {
    if (message) message.textContent = text;
  };
  if (!window.PublicKeyCredential || !navigator.credentials) {
    button.disabled = true;
    showError("This browser does not support passkeys. Use a password instead.");
    return;
  }

  const setBusy = (busy) => {
    if (busy) {
      button.dataset.label = button.textContent ?? "";
      button.textContent = "Waiting for passkey...";
      button.disabled = true;
      button.setAttribute("aria-busy", "true");
      return;
    }
    button.textContent = button.dataset.label ?? "Use passkey";
    button.disabled = false;
    button.removeAttribute("aria-busy");
  };
  const isCancellation = (error) =>
    error instanceof Error &&
    (error.name === "NotAllowedError" || error.name === "AbortError");

  const fromBase64Url = (text) => {
    const padded = text.replace(/-/g, "+").replace(/_/g, "/") + "===".slice((text.length + 3) % 4);
    const raw = atob(padded);
    const bytes = new Uint8Array(raw.length);
    for (let i = 0; i < raw.length; i += 1) bytes[i] = raw.charCodeAt(i);
    return bytes;
  };
  const toBase64Url = (buffer) => {
    const bytes = new Uint8Array(buffer);
    let binary = "";
    for (const byte of bytes) binary += String.fromCharCode(byte);
    return btoa(binary).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
  };

  button.addEventListener("click", async () => {
    showError("");
    const wasFocused = document.activeElement === button;
    setBusy(true);
    try {
      const email = document.getElementById("passkey-email");
      const optionsResponse = await fetch(button.dataset.optionsUrl, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ email: email instanceof HTMLInputElement ? email.value : "" }),
      });
      if (!optionsResponse.ok) {
        showError("Could not start passkey sign-in.");
        return;
      }
      const { options } = await optionsResponse.json();
      const publicKey = {
        ...options,
        challenge: fromBase64Url(options.challenge),
        allowCredentials: (options.allowCredentials ?? []).map((entry) => ({
          ...entry,
          id: fromBase64Url(entry.id),
        })),
      };
      const credential = await navigator.credentials.get({ publicKey });
      if (!credential) {
        showError("Passkey prompt was cancelled.");
        return;
      }
      const payload = {
        id: credential.id,
        rawId: toBase64Url(credential.rawId),
        type: credential.type,
        response: {
          authenticatorData: toBase64Url(credential.response.authenticatorData),
          clientDataJSON: toBase64Url(credential.response.clientDataJSON),
          signature: toBase64Url(credential.response.signature),
          userHandle:
            credential.response.userHandle === null
              ? null
              : toBase64Url(credential.response.userHandle),
        },
      };
      let finishUrl = button.dataset.finishUrl ?? "/auth/passkey";
      const next = button.dataset.next ?? "";
      if (next !== "") {
        finishUrl += (finishUrl.includes("?") ? "&" : "?") + "next=" + encodeURIComponent(next);
      }
      const finish = await fetch(finishUrl, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(payload),
      });
      if (!finish.ok) {
        showError("Passkey sign-in failed.");
        return;
      }
      if (finish.redirected) {
        window.location.assign(finish.url);
        return;
      }
      window.location.assign(next !== "" ? next : "/tasks");
    } catch (error) {
      showError(isCancellation(error) ? "Passkey prompt was cancelled." : "Passkey sign-in failed.");
    } finally {
      setBusy(false);
      if (wasFocused) button.focus();
    }
  });
})();
