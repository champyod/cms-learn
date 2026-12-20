import { defineConfig } from "vite";
import tailwindcss from "@tailwindcss/vite";

export default defineConfig({
  root: "design",
  publicDir: "../web/public",
  plugins: [tailwindcss()],
  server: { port: 3000 },
});
