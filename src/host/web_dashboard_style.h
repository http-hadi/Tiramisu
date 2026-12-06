#pragma once

// Shared chrome for the local upload, controls and update pages.
#define TRT_WEB_STYLE \
  ":root {\n" \
  "  color-scheme: dark;\n" \
  "  --canvas: #141713;\n" \
  "  --panel: #1c201a;\n" \
  "  --raised: #242923;\n" \
  "  --line: #373e32;\n" \
  "  --ink: #f4f2e9;\n" \
  "  --muted: #aeb8a8;\n" \
  "  --accent: #d7eca8;\n" \
  "  --on-accent: #182012;\n" \
  "  --danger: #f3a89f;\n" \
  "  --radius: 10px;\n" \
  "}\n" \
  "* { box-sizing: border-box; }\n" \
  "body { margin: 0 auto; background: var(--canvas); color: var(--ink);\n" \
  "  font: 15px/1.5 system-ui, \"Segoe UI\", sans-serif; }\n" \
  "a { color: var(--accent); text-underline-offset: 4px; }\n" \
  "button, input, select { font: inherit; }\n" \
  "button { cursor: pointer; }\n" \
  "button:disabled { opacity: .55; cursor: default; }\n" \
  "button, input, select, .btn { border-radius: 6px; }\n" \
  ":focus-visible { outline: 2px solid var(--accent); outline-offset: 3px; }\n" \
  "h1, h2 { margin-top: 0; letter-spacing: -.036em; line-height: 1.16; }\n" \
  "h1 { font-size: clamp(28px, 5vw, 42px); font-weight: 680; }\n" \
  "h2 { font-size: 21px; font-weight: 640; }\n" \
  "p { margin-block: 0 14px; }\n" \
  "[hidden] { display: none !important; }\n" \
  "@media(prefers-reduced-motion:reduce) {\n" \
  "  * { animation: none !important; transition: none !important; scroll-behavior: auto !important; }\n" \
  "}\n"
