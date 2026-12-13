// The header's face toggle: one click flips dark and light, and the choice sticks.
//
// The OS media query decides the face until the reader chooses; the `data-face` attribute on the root
// outranks it by order in tokens.css, so the choice sticks until they toggle again. Every page loads
// this script, so the toggle is one control, not a per-page feature.
(() => {
  const KEY = "cms-face";

  const prefersLight = () =>
    window.matchMedia && window.matchMedia("(prefers-color-scheme: light)").matches;

  const currentFace = () => {
    const set = document.documentElement.getAttribute("data-face");
    if (set === "dark" || set === "light") {
      return set;
    }
    return prefersLight() ? "light" : "dark";
  };

  const apply = (face) => {
    if (face === currentFace()) {
      return;
    }
    document.documentElement.setAttribute("data-face", face);
    window.localStorage.setItem(KEY, face);
    document.dispatchEvent(new CustomEvent("cms-face-change", { detail: face }));
  };

  const stored = window.localStorage.getItem(KEY);
  if (stored === "dark" || stored === "light") {
    document.documentElement.setAttribute("data-face", stored);
  }

  document.addEventListener("click", (event) => {
    const target = event.target instanceof HTMLElement ? event.target.closest(".tb-theme-toggle") : null;
    if (target !== null) {
      apply(currentFace() === "light" ? "dark" : "light");
    }
  });
})();
