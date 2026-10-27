import type { NextConfig } from "next";

const nextConfig: NextConfig = {
  // The deployed image runs `next build` and serves the result, so the token stylesheet and the font
  // are plain static assets under /public — no second styling pipeline, no CSS framework.
  reactStrictMode: true,
  poweredByHeader: false,
  // A student on a school laptop opens this over a phone hotspot; the pages are derived from files
  // in the repo, so nothing about them is request-scoped and the whole tree can be prerendered.
  output: "standalone",
};

export default nextConfig;
