import { defineConfig } from "vite";
import tailwindcss from "@tailwindcss/vite";

export default defineConfig({
  root: "design",
  plugins: [tailwindcss()],
  server: { port: 3000 },
});
