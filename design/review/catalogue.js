/* The design decision catalogue for cms-learn's frontend.
 *
 * This file decides nothing. Every dimension lists the option space, each option carries the
 * design-theory lens it trades on, and every dimension accepts an answer that is not on the list.
 * Nothing is preselected and nothing is removed; options that conflict with a recorded invariant or
 * ADR are marked `flag` so the conflict is visible rather than silently filtered out.
 *
 * Loaded as a classic script (no build step, no module CORS problems over file://).
 */
window.DESIGN_CATALOGUE = {
  version: 1,
  note:
    "No option is selected. Choose one per dimension (or several where marked multi). " +
    "Every dimension has a free-text field: if the real answer is not here, write it and the list " +
    "stays open rather than pretending it was complete.",

  theory: [
    ["Hick's law", "Decision time rises with the log of the number of visible choices. Fewer, clearer options at each moment beat a complete menu."],
    ["Fitts's law", "Time to hit a target depends on distance and size. Primary actions deserve size and proximity, not equal weight."],
    ["Jakob's law", "People expect your product to work like the other products they use. Novelty costs learning."],
    ["Gestalt: proximity", "Elements close together read as one group; whitespace is a stronger grouping signal than a border."],
    ["Gestalt: common region", "A shared background or container groups items more strongly than similarity of style."],
    ["Recognition over recall", "Showing the option beats making the user remember it. Relevant to menus, samples, and saved state."],
    ["Progressive disclosure", "Defer secondary detail to a second layer so the first screen answers one question."],
    ["Signal-to-noise (Tufte)", "Every mark that is not data competes with data. Decoration has a measurable cost in scan time."],
    ["Reading measure", "Prose reads fastest around 45–75 characters per line; past ~80 the eye loses the return sweep."],
    ["Typographic scale", "A consistent ratio between sizes makes hierarchy legible; adjacent sizes below ~1.15 read as a mistake."],
    ["WCAG 2.2 AA", "4.5:1 for body text, 3:1 for large text and UI boundaries, visible focus, 200% text resize without loss."],
    ["Colour independence (1.4.1)", "Colour may not be the only carrier of meaning. Pair every status hue with a word, icon or shape."],
    ["Dark-mode halation", "Pure white on pure black smears for astigmatic readers; near-black grounds and ~87% ink reduce it."],
    ["Doherty threshold", "Feedback under ~400 ms keeps attention on the task; beyond it, perceived wait grows non-linearly."],
    ["Skeleton vs spinner", "A skeleton communicates layout and shortens perceived wait; a spinner communicates only that something happens."],
    ["Goal-gradient effect", "Effort accelerates near a visible goal. Progress that is shown is progress that motivates."],
    ["Zeigarnik effect", "Unfinished work stays salient. A visible next step pulls a learner back; a hidden one does not."],
    ["Flow (challenge–skill)", "Engagement sits where difficulty slightly exceeds current skill. The difficulty band is a flow instrument."],
    ["Split attention (Mayer)", "Two sources that must be integrated mentally cost more than one integrated source."],
    ["Information scent", "Users follow cues that promise the content they want; labels and previews are navigation."],
    ["Tesler's law", "Complexity is conserved. Moving it off the screen moves it onto the person, or onto the system."],
    ["Thumb zone", "On phones the comfortable area is the lower half; destructive or primary actions belong within reach."],
    ["Thai script constraints", "No case, stacked vowels and tone marks, no italic tradition. Hierarchy must come from size, weight and spacing."],
    ["Peak–end rule", "A session is remembered by its emotional peak and its ending. The verdict screen is the ending."],
    ["Banner blindness", "Anything shaped like an ad or a system notice is skipped. Important state must not borrow that shape."],
  ],

  layers: [
    {
      id: "direction",
      title: "1 · Direction, metaphor and voice",
      intro:
        "This layer fixes what the product is before any pixel exists. Every later choice is cheaper " +
        "to change than this one, and every later choice reads differently depending on it. The current " +
        "tokens name a direction (\"judge mono\", operator/terminal-adjacent) but no metaphor, no voice, " +
        "and no stated personality.",
      dimensions: [
        {
          id: "metaphor",
          title: "What is the product's mental model?",
          scope: "both",
          question:
            "When a learner opens the home page, what should they believe they are looking at?",
          why:
            "The metaphor sets which conventions feel obvious and which feel wrong. A console invites " +
            "commands and state; a workbook invites sequence; a dashboard invites scanning. Getting this " +
            "wrong makes every later screen feel slightly off even when each one is well built.",
          current: "The token comment calls the surface \"terminal-adjacent\", but no page states a metaphor.",
          kind: "metaphor",
          mode: "single",
          options: [
            { id: "console", name: "Operator console", desc: "A machine you drive; the system reports state and you act.", see: "Lines of state — what passed, what failed, what is queued — and a prompt at the bottom where you type the next command.", demo: { type: "console" }, theory: "Matches an expert mental model and keeps signal-to-noise high, but offers novices no visible next step. Strong with technical users, weak with first-timers (Jakob's law cuts against you because students know LMS pages, not terminals)." },
            { id: "workbook", name: "Workbook / problem set", desc: "A book of exercises you work through in order.", see: "A numbered table of contents beside one open exercise, with previous and next page.", demo: { type: "workbook" }, theory: "Recognition over recall: the path is visible and linear. Excellent for a curriculum, poor for browsing, and it makes the bank feel finite." },
            { id: "classroom", name: "Classroom with a teacher", desc: "A course, an instructor, assignments and progress.", see: "A class banner, assignments with due dates and ticks, and a class-average line.", demo: { type: "classroom" }, theory: "Borrows the strongest existing schema a student has (Jakob's law). The risk is dashboard gravity: status widgets multiply until content loses the first screen." },
            { id: "dojo", name: "Training dojo / gym", desc: "Practice reps, belts, mastery through repetition.", see: "A belt strip, today's reps with ticks, a streak counter.", demo: { type: "dojo" }, theory: "Goal-gradient and mastery framing motivate return visits; extrinsic rewards can crowd out intrinsic interest once the belt stops moving." },
            { id: "textbook", name: "Textbook / editorial publication", desc: "A readable document with chapters and a strong typographic voice.", see: "A centred page of prose under a chapter heading, page number at the foot.", demo: { type: "textbook" }, theory: "Best reading experience (measure, hierarchy lines up with reading research). Weak fit for a judge, where the loop is submit → verdict, not read → close." },
            { id: "instrument", name: "Lab instrument", desc: "Precise, monospaced, data-dense; you read measurements.", see: "Small numeric readouts — time, memory, tests, score — each with an exact limit bar.", demo: { type: "instrument" }, theory: "High trust and high density; invites tabular numerals, timelines and exact limits. Intimidates the TOI-Zero learner the bank explicitly serves." },
            { id: "arcade", name: "Arcade / game", desc: "Playful, immediate feedback, reward loops.", see: "A level card, star rating, score, and one big Play next button.", demo: { type: "arcade" }, theory: "Peak–end rule favours the celebratory verdict. Risks credibility with teachers and parents, and celebrates solving over understanding." },
            { id: "coach", name: "Mentor conversation", desc: "One next step at a time, explained in plain language.", see: "One message explaining why the next task is next, one Start button, a quiet link to the whole ladder.", demo: { type: "coach" }, theory: "Cuts Hick's law at the root: one decision on screen. Hides the map, so a learner cannot see where they are going; needs a separate overview to compensate." },
            { id: "canvas", name: "Blank IDE workspace", desc: "Freedom: open a file, write, run, no prescribed order.", see: "An editor filling the page, a task picker, and no ordering at all.", demo: { type: "canvas" }, theory: "Maximum autonomy for experts, maximum cognitive load for novices. Information scent disappears: nothing tells a beginner where to start." },
            { id: "hybrid", name: "Two modes: guide and operator", desc: "A guided learner mode and a terse operator mode over the same data.", see: "A Guided/Operator switch; the guided pane states the next step, the operator pane states exact counts.", demo: { type: "hybrid" }, theory: "Serves both audiences honestly, at the cost of designing and testing two shells. Tesler's law says the complexity does not vanish, it moves into the product." },
          ],
        },
        {
          id: "energy",
          title: "Energy: calm or charged?",
          scope: "both",
          question: "How much visual energy should the product carry?",
          why:
            "Energy is carried by saturation, contrast, motion and density together. A learning tool that " +
            "is too calm reads as a reference document; too charged and it competes with the problem text.",
          current: "The shipped pages carry no expression of their own: daisyUI defaults on a lime accent, and nothing states whether the product should feel sharp, calm or dense.",
          kind: "energy",
          mode: "single",
          options: [
            { id: "very-calm", name: "Very calm", desc: "Muted ground, low saturation, almost no motion.", see: "Grey type, a hairline progress bar, a plain outlined button. Nothing on the page is coloured.", demo: { level: 0 }, theory: "Minimises distraction, suits long reading; risks reading as unfinished or as documentation rather than a place to work." },
            { id: "calm", name: "Calm", desc: "Quiet surfaces, one accent used sparingly.", see: "Same grey page; the button is the only filled dark element and the bar is thin.", demo: { level: 1 }, theory: "The current token direction. Protects the statement as the loudest thing on the page (signal-to-noise)." },
            { id: "balanced", name: "Balanced", desc: "Quiet base with confident accents on actions and verdicts.", see: "A blue rule marks the task, the bar is blue and thicker, the meta line picks up the accent.", demo: { level: 2 }, theory: "Uses colour as salience, not decoration: the eye lands on what can be acted on (Gestalt similarity)." },
            { id: "charged", name: "Charged", desc: "Strong accent blocks, visible progress, small animations.", see: "Tinted panel, blue filled button, the bar animates, and a completion strip appears.", demo: { level: 3 }, theory: "Raises arousal and return rate; increases the risk that decoration reads as data (Tufte) and that motion fights concentration." },
            { id: "high", name: "Very charged", desc: "Bold colour fields, celebratory feedback, game-like.", see: "A gradient panel, stars, a glowing bar and a celebration strip on the same screen.", demo: { level: 4 }, theory: "Memorable peak moments (peak–end), but sustained high arousal is tiring for 90-minute problem sessions." },
          ],
        },
        {
          id: "technicality",
          title: "Register: technical or human?",
          scope: "both",
          question: "Does the interface speak like a tool or like a person?",
          why:
            "This decides microcopy, error language, empty states and even iconography. Mixed register is " +
            "the most common reason an interface feels assembled rather than designed.",
          current: "The shipped screens are a conventional dashboard — labelled panels, a top bar, no signal that the product is aimed at people who already write code.",
          kind: "scale5",
          mode: "single",
          options: [
            { id: "tool", name: "Tool", desc: "Labels are nouns and numbers; no encouragement.", theory: "Low noise and high credibility with experts. Novices cannot tell whether a failure is theirs or the system's." },
            { id: "mostly-tool", name: "Mostly tool", desc: "Terse, factual, with plain-language explanations on demand.", theory: "Keeps the default surface quiet while honouring progressive disclosure for the people who need the explanation." },
            { id: "neutral", name: "Neutral product", desc: "Short sentences, no personality either way.", theory: "Safe and translatable; tends to feel generic, and generic copy is where trust leaks in an exam-adjacent product." },
            { id: "mostly-human", name: "Mostly human", desc: "Speaks to \"you\", explains what happened and what to do.", theory: "Error recovery improves when the message names the cause and the next action (Nielsen heuristic 9). Costs vertical space." },
            { id: "plain-plus-verbatim", name: "Plain sentence + compiler output", desc: "One plain sentence naming the fix, then the compiler's exact text unchanged.", see: "A short plain headline, then the raw compiler line underneath, copyable.", theory: "What Kattis and DOMjudge ship, and what NN/g asks for: hide jargon from the headline, keep it available for diagnosis. The raw text stays searchable, and it never contradicts the compiler the student will meet elsewhere." },
            { id: "human", name: "Human / mentor", desc: "Warm, direct, occasionally first person.", theory: "Builds the coach relationship; can read as condescending to a strong olympiad student if praise is unearned." },
          ],
        },
        {
          id: "era",
          title: "Visual idiom: which design language?",
          scope: "both",
          question: "Which visual tradition should the surfaces borrow from?",
          why:
            "The idiom supplies the default rules for spacing, borders, type and motion. Choosing one is " +
            "what makes a set of screens look like one product; mixing two is what makes it look templated.",
          current: "The shipped build uses utility classes and the current daisyUI release, so it reads as a product of its own time rather than a chosen era.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "terminal", name: "Terminal / early computing", desc: "Mono type, hard edges, status colours, no ornament.", theory: "The current token direction. High signal-to-noise and a natural fit for a judge; historically coded as \"expert tool\", which raises the entry barrier." },
            { id: "swiss", name: "Swiss international style", desc: "Grid, sans-serif, asymmetric balance, restrained palette.", theory: "Built for legibility and hierarchy; the grid does the work that decoration would otherwise do. Neutral enough to age well." },
            { id: "editorial", name: "Editorial print", desc: "Serif display, generous measure, rules and captions.", theory: "Reading research favours it for prose; feels slow and static around a code editor and live verdicts." },
            { id: "brutalist", name: "Neo-brutalist web", desc: "Thick borders, hard offset shadows, raw colour blocks.", theory: "High distinctiveness and honest affordances (borders show hit areas). Loud, and hostile to dense Thai text." },
            { id: "soft", name: "Soft / rounded product UI", desc: "Large radii, soft shadows, tinted surfaces.", theory: "Friendly and familiar to students (Jakob's law); shadows and tints add noise to tables of numbers and blur the judge's seriousness." },
            { id: "material", name: "Material / Fluent-like", desc: "Elevation, filled fields, standard component grammar.", theory: "Zero learning cost for anyone who has used an Android or Microsoft product. Also zero differentiation, and the elevation model fights a 2px grid." },
            { id: "data", name: "Data / dashboard", desc: "Cards, charts, KPI blocks, dense grids.", theory: "Makes progress legible at a glance; invites metric theatre, where a number exists because a card had room for it." },
            { id: "paper", name: "Paper / notebook", desc: "Warm ground, ruled lines, handwriting accents.", theory: "Lowers exam anxiety and suits Thai editorial culture; clashes with code, which is the core artefact." },
            { id: "minimal-jp", name: "Minimal / Japanese", desc: "Extreme whitespace, few rules, one accent.", theory: "Calm and confident; whitespace is expensive on a small laptop and can push the next action below the fold." },
            { id: "retro-futurist", name: "Retro-futurist", desc: "Glow, scanlines, neon on dark.", theory: "Strong identity for a competitive-programming audience; glow reduces text contrast and reads as costume rather than tool." },
            { id: "a11y-first", name: "Accessibility-first plain", desc: "High contrast, native controls, no decoration.", theory: "Best measured accessibility and the lowest risk; may be read as institutional software, which affects perceived quality (aesthetic–usability effect)." },
          ],
        },
        {
          id: "voice",
          title: "Microcopy voice",
          scope: "both",
          question: "Who is speaking in labels, errors and empty states?",
          why:
            "Voice is the cheapest personality and the hardest to change later, because it touches every " +
            "template and every translation. Thai and English must carry the same voice, not a translation " +
            "of one.",
          current: "The shipped copy is formal Thai with system phrasing (เข้าสู่ระบบ, แบบฝึกหัดทั้งหมด); no rule yet says how the product should sound.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "operator", name: "Terse operator", desc: "\"Compile failed. Line 12.\"", theory: "Minimal tokens, maximal signal. Withholds the \"what to do next\" that novices need (heuristic 9)." },
            { id: "coach", name: "Encouraging coach", desc: "\"Almost — the memory limit is the blocker. Try reducing the table.\"", flag: "Conflicts with decision 3 (Tool): warm encouragement in a terse surface reads as two products.", theory: "Supports error recovery and self-efficacy; risks praise inflation, which strong students read as noise." },
            { id: "teacher", name: "Teacher / examiner", desc: "\"Your solution passed 8 of 10 tests.\"", theory: "Clear authority and honest assessment; can feel cold when it is the only voice in the product." },
            { id: "peer", name: "Peer", desc: "\"This one's a BFS. Ready?\"", flag: "Conflicts with decision 3 (Tool): jokes are the first thing a terse register removes.", theory: "Low power distance suits Thai student culture; jokes age badly and do not translate." },
            { id: "neutral", name: "Neutral product voice", desc: "\"Submit\", \"Saved\", \"No tasks match.\"", theory: "Predictable and easy to localise; gives no help at the moment help is most valuable." },
            { id: "formal-th", name: "Formal Thai academic", desc: "A neutral register close to Thai textbooks and exams.", theory: "High credibility with teachers and parents; can feel distant to teenagers, and English must then sound equally formal or the two locales diverge." },
            { id: "playful", name: "Playful", desc: "Light humour, exclamation, game language.", flag: "Conflicts with decision 3 (Tool) and with decision 4 (Terminal): humour is the opposite of a terminal's voice.", theory: "Raises affect and return rate; clashes with the seriousness of a graded exercise and is the voice most likely to fail translation." },
            { id: "bilingual-mirror", name: "Mirrored bilingual voice", desc: "Each locale written natively in its own register, checked for equivalent intent.", theory: "Best localisation quality; doubles the copy work and needs a native reviewer per locale." },
          ],
        },
        {
          id: "logo",
          title: "How present is the mark?",
          scope: "both",
          question: "What role does the logo play in the working surface?",
          why:
            "A mark in the header is navigation; a mark in the hero is branding. The two compete for " +
            "attention with the learner's actual task, especially on the home page where the next action lives.",
          current: "The bar prints the site name as plain text with no mark, no icon and no lockup.",
          kind: "logo",
          mode: "single",
          options: [
            { id: "mark-word", name: "Mark + wordmark", desc: "Current header: symbol beside \"CMS Learn\".", theory: "Best recognition and a stable home link; consumes 150–200 px of a small header." },
            { id: "word", name: "Wordmark only", desc: "Text only, no symbol in chrome.", theory: "Quiet and typographic; the mark loses reinforcement but the header gains space for navigation." },
            { id: "mark", name: "Mark only", desc: "Symbol as the home link, name in the title and footer.", theory: "Compact and confident once the mark is known; a new user has no name to remember, so it delays recognition." },
            { id: "hero", name: "Oversized hero mark", desc: "Large mark on the home page, compact in chrome.", theory: "Strong first impression (aesthetic–usability); pushes the curriculum below the fold on laptops." },
            { id: "none", name: "No mark in the app chrome", desc: "The product name appears only in the document title and footer.", theory: "Maximum content focus; the interface stops feeling like a product, which is fine for a single-school tool and wrong for a shared bank." },
          ],
        },
      ],
    },
    {
      id: "colour",
      title: "2 · Colour",
      intro:
        "Colour is the cheapest way to make a screen feel like a different product, and the easiest way " +
        "to make it inaccessible. This layer is decided after the ground and the accent, then the status " +
        "palette, then the contrast floor — in that order, because each constrains the next.",
      dimensions: [
        {
          id: "ground",
          title: "The ground",
          scope: "both",
          question: "What is the base surface the whole product sits on?",
          why:
            "The ground sets the perceived time of day, the seriousness of the tool and the contrast " +
            "budget for everything else. It is also the choice most likely to be re-litigated, so it " +
            "should be recorded with its reason.",
          current: "Near-black olive #0f110c, ink #e4ead6, measured 15.41:1 body contrast.",
          kind: "ground",
          mode: "single",
          options: [
            { id: "olive", name: "Near-black olive", desc: "#0f110c ground, warm green-tinted ink.", theory: "Distinctive without being loud, and the green cast makes lime read as a system colour rather than a sticker. Warm dark grounds halate less than pure black.", demo: { bg: "#0f110c", ink: "#e4ead6", muted: "#97a381", line: "#2f3826" } },
            { id: "neutral-dark", name: "Neutral near-black", desc: "#0b0b0b, no hue cast.", theory: "Maximum neutrality: any accent works and nothing competes. Reads as developer tooling and can feel anonymous.", demo: { bg: "#0b0b0b", ink: "#e8e8e8", muted: "#9a9a9a", line: "#2a2a2a" } },
            { id: "warm-dark", name: "Warm black", desc: "#141210 with brown-black surfaces.", theory: "Paper-like warmth reduces the coldness of dark UI; reduces the contrast between code and prose, which can blur the judge's authority.", demo: { bg: "#141210", ink: "#ece5da", muted: "#a3988a", line: "#322c25" } },
            { id: "oled", name: "True black (OLED)", desc: "#000000 ground.", theory: "Saves power on OLED and gives maximum contrast; pure black plus light text is the classic halation case for astigmatic readers.", demo: { bg: "#000000", ink: "#ededed", muted: "#8f8f8f", line: "#262626" } },
            { id: "navy", name: "Deep navy", desc: "#0b1220 with blue-grey surfaces.", theory: "Reads as institutional and trustworthy; blue is the most over-used product colour, so the accent has to work harder to stand out.", demo: { bg: "#0b1220", ink: "#e2e8f0", muted: "#94a3b8", line: "#1e293b" } },
            { id: "slate", name: "Dark slate", desc: "#111827, cool grey surfaces.", theory: "The default of modern dev tools: familiar and safe, low identity, and status colours sit naturally on it.", demo: { bg: "#111827", ink: "#e5e7eb", muted: "#9ca3af", line: "#1f2937" } },
            { id: "cream", name: "Warm cream", desc: "#faf6ee ground, near-black ink.", theory: "Best for long reading and gentlest under fluorescent classroom light; dark editor panels then stand out as objects, which can be an advantage.", demo: { bg: "#faf6ee", ink: "#1b1a17", muted: "#6b665c", line: "#e2dccf" } },
            { id: "paper", name: "Paper white", desc: "#fdfdfb with hairline rules.", theory: "Maximum legibility and print affinity; on a projector or a dim room it is glaring, and it makes the product feel like a document.", demo: { bg: "#fdfdfb", ink: "#151515", muted: "#6a6a6a", line: "#e4e4e4" } },
            { id: "grey", name: "Neutral light grey", desc: "#f5f6f7 ground, white cards.", theory: "The standard admin-surface pattern: cards read as objects and tables read cleanly. It is the least distinctive option available.", demo: { bg: "#f5f6f7", ink: "#1a1a1a", muted: "#666b70", line: "#e1e3e5" } },
            { id: "sepia", name: "Sepia", desc: "#f4ecd8 ground.", theory: "Reduces blue light and eye strain for long sessions; reads as a reading app rather than a judge, and can look aged.", demo: { bg: "#f4ecd8", ink: "#2b2419", muted: "#7a6c52", line: "#e0d3b8" } },
            { id: "hc", name: "High-contrast black/white", desc: "#000 on #fff with no mid-tones.", theory: "Maximum measured accessibility; removes the ability to use tone for hierarchy, so structure must be carried by type and rules.", demo: { bg: "#ffffff", ink: "#000000", muted: "#333333", line: "#000000" } },
            { id: "dual", name: "Dual ground: light content, dark code", desc: "Reading surfaces light, editor and verdict dark.", theory: "Gives prose its best reading conditions and code its best ones (split by function, not fashion). Risks feeling like two products unless the type and spacing stay identical.", demo: { bg: "#faf6ee", ink: "#1b1a17", muted: "#6b665c", line: "#e2dccf" } },
          ],
        },
        {
          id: "accent",
          title: "The accent hue",
          scope: "both",
          question: "Which colour is allowed to mean \"act here\"?",
          why:
            "One accent is a promise: this colour marks the next action and nothing else. The hue itself " +
            "carries meaning — green reads as correct, red as failure, amber as warning — so an accent that " +
            "collides with a status colour creates ambiguity that no label fully fixes.",
          current: "Lime #9ae600, used for the primary action, the current rung and success.",
          kind: "accent",
          mode: "single",
          options: [
            { id: "lime", name: "Lime", desc: "#9ae600", theory: "High visibility on dark and unmistakably \"system\", but it is also the success colour, so \"act\" and \"correct\" share a signal.", demo: { bg: "#9ae600", on: "#0f110c" } },
            { id: "emerald", name: "Emerald", desc: "#10b981", theory: "Calm, positive, reads as success; low differentiation from the success state it will sit beside.", demo: { bg: "#10b981", on: "#04120c" } },
            { id: "teal", name: "Teal", desc: "#14b8a6", theory: "Distinct from both success and warning, cool and technical; can disappear against a dark teal-ish ground.", demo: { bg: "#14b8a6", on: "#04120f" } },
            { id: "cyan", name: "Cyan", desc: "#06b6d4", theory: "Strong on dark grounds and reads as information rather than success; on light grounds it fails contrast at small sizes.", demo: { bg: "#06b6d4", on: "#04141a" } },
            { id: "blue", name: "Blue", desc: "#3b82f6", theory: "The safest action colour (Jakob's law: links and buttons are blue). It carries no urgency and no craft.", demo: { bg: "#3b82f6", on: "#08111f" } },
            { id: "indigo", name: "Indigo", desc: "#6366f1", theory: "Modern and calm, good on light grounds; on dark it can read as dimmed and competes with focus rings.", demo: { bg: "#6366f1", on: "#0a0a1a" } },
            { id: "violet", name: "Violet", desc: "#8b5cf6", theory: "Distinctive and creative; least\"serious\" of the cool hues and the furthest from the judge's status palette.", demo: { bg: "#8b5cf6", on: "#120a1f" } },
            { id: "magenta", name: "Magenta", desc: "#ec4899", theory: "Maximum differentiation from status colours; strongly gendered and stylistically loud, which splits a classroom audience.", demo: { bg: "#ec4899", on: "#1f0713" } },
            { id: "amber", name: "Amber", desc: "#f59e0b", theory: "Warm and attention-grabbing; it is already the warning colour, so \"submit\" would read as \"caution\".", demo: { bg: "#f59e0b", on: "#1c1203" } },
            { id: "orange", name: "Orange", desc: "#f97316", theory: "Energetic and distinct; similar collision with warning and weaker contrast on light grounds.", demo: { bg: "#f97316", on: "#1d0d02" } },
            { id: "red", name: "Red", desc: "#ef4444", theory: "Highest urgency; unusable as a general action colour because it is the failure colour and raises anxiety before a submission.", demo: { bg: "#ef4444", on: "#1d0606" } },
            { id: "mono", name: "No accent (ink only)", desc: "Actions are weight, underline and border.", theory: "Removes hue ambiguity entirely and survives any colour-blindness and monochrome print; actions become slower to find (Hick) and the product loses its one memorable cue.", demo: { bg: "#e4ead6", on: "#0f110c" } },
          ],
        },
        {
          id: "accent-count",
          title: "How many brand colours?",
          scope: "both",
          question: "How many non-status colours may the interface use?",
          why:
            "Every additional brand colour is a new thing the eye must classify. The classification cost " +
            "is paid on every screen, while the benefit is usually paid once, on a marketing page.",
          current: "The shipped tokens carry lime as the accent and then four more hues for status, so the interface already spends five colours on meaning.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "one", name: "One accent", desc: "A single hue for every primary action.", theory: "Strongest possible signal: if it is that colour, it is actionable. Forces everything else to earn attention through type and space." },
            { id: "one-plus", name: "One accent + semantic", desc: "One brand hue, plus the four status colours.", theory: "The standard compromise. Status colours stay meaningful because they are never used decoratively." },
            { id: "two", name: "Two brand colours", desc: "Primary and secondary, e.g. action and navigation.", theory: "Allows a second hierarchy level without new shapes; doubles the chance of a colour meaning two things." },
            { id: "track", name: "One hue per track", desc: "USACO and IOI each get a hue; tasks inherit it.", theory: "Makes the two routes visible in lists without labels (Gestalt similarity). Breaks the \"one colour = act\" promise and puts level back on a task by the side door.", flag: "Touches invariant 1: a task must not read differently per track" },
            { id: "gradient", name: "Gradient identity", desc: "A two-stop gradient used for primary surfaces.", theory: "Memorable and modern; gradients carry no semantic value, hurt text contrast, and date faster than any other colour decision." },
            { id: "none", name: "No brand colour", desc: "Ink, grey and the status palette only.", theory: "Maximum seriousness and zero ambiguity; the product has no visual signature at all, which is a real cost for a bank shared across schools." },
          ],
        },
        {
          id: "scheme",
          title: "The palette pair: dark and light",
          scope: "both",
          question: "Which colours are best-fit on a dark ground and on a light one?",
          why:
            "A single accent cannot serve both grounds: lime passes on near-black and fails on cream. A palette " +
            "pair states the dark set and the light set separately, so neither theme is an inversion of the other.",
          current: "The shipped palette is one light olive set, a lime accent and four status hues; there is no dark set to compare against.",
          kind: "scheme",
          mode: "single",
          options: [
            { id: "olive-lime", name: "Olive & lime", desc: "Today's dark family, with a deepened lime for light.", theory: "Keeps the shipped identity in dark and darkens the accent to #4a7a00 on cream, where lime measures ~1.9:1.", demo: { dark: { bg: "#0f110c", ink: "#e4ead6", acc: "#9ae600", inkOn: "#0f110c" }, light: { bg: "#f6f5ee", ink: "#1c1e16", acc: "#4a7a00", inkOn: "#ffffff" } } },
            { id: "ink-emerald", name: "Ink & emerald", desc: "Warm-black ink with emerald in both themes.", theory: "Emerald holds 4.6:1 on cream at #0a7d57, so the light theme keeps the same hue family instead of switching colour.", demo: { dark: { bg: "#12140f", ink: "#e6ead9", acc: "#10b981", inkOn: "#04150e" }, light: { bg: "#f7f8f3", ink: "#161a12", acc: "#0a7d57", inkOn: "#ffffff" } } },
            { id: "graphite-amber", name: "Graphite & amber", desc: "Neutral graphite, amber accent.", theory: "Amber reads as warning in many judges, so the accent doubles as a caution colour; the dark set keeps it bright and the light set darkens it to #9a5b00.", demo: { dark: { bg: "#14171a", ink: "#e7eaed", acc: "#f5b301", inkOn: "#1a1200" }, light: { bg: "#f7f6f2", ink: "#1a1c1f", acc: "#9a5b00", inkOn: "#ffffff" } } },
            { id: "navy-sky", name: "Navy & sky", desc: "Cool navy ground, sky-blue accent.", theory: "Institutional and calm; sky is legible on navy but needs #0b6fa4 on white to pass 4.5:1.", demo: { dark: { bg: "#0d141f", ink: "#e2e8f0", acc: "#38bdf8", inkOn: "#04202b" }, light: { bg: "#f4f7fb", ink: "#131a24", acc: "#0b6fa4", inkOn: "#ffffff" } } },
            { id: "paper-vermillion", name: "Paper & vermillion", desc: "Warm paper light theme, ember dark theme.", theory: "Reading-first on cream and warm in dark; vermillion collides with the failure hue, which a glyph has to carry.", demo: { dark: { bg: "#17130f", ink: "#ece3d6", acc: "#e05c48", inkOn: "#1a0a06" }, light: { bg: "#fbf7ef", ink: "#241d16", acc: "#b03a24", inkOn: "#ffffff" } } },
          ],
        },
        {
          id: "light-set",
          title: "The light set: values authored for the light ground",
          scope: "both",
          question: "Which values carry the light face, now that it is not the dark set inverted?",
          why:
            "Measured on the light ground, the dark set's status hues fall to 1.58:1 - 2.60:1 and the accent to " +
            "4.72:1, both under the recorded AAA floor of 7:1, so the light face needs its own accent and its own " +
            "four status hues derived for that ground. Every value below is the lightest step of its own hue that " +
            "still clears 7.02:1, so nothing here is picked by eye. A tonal-ramp derivation (tone 40 of one seed) was " +
            "considered and is not a separate option: at the AAA ceiling it renders the same as the deepened hues.",
          current: "No light set exists. web/tokens.css defines a dark ground only, and every pair demo carried the dark status hues onto the light ground unchanged.",
          kind: "lightset",
          mode: "single",
          options: [
            { id: "deepened", name: "Deepen the recorded hues", desc: "Emerald becomes #086043; the four status hues darken to the AAA ceiling.", theory: "One hue identity across themes, so the accent means the same thing at night and in daylight (Gestalt similarity); at the AAA ceiling the emerald has to become a deep forest green that reads heavier than the dark face's bright accent, and its hue sits beside the accepted status green.", demo: { dark: { bg: "#12140f", ink: "#e6ead9", acc: "#10b981", inkOn: "#04150e", status: ["#9ae600", "#e6c300", "#ff6b6b", "#6bb8ff"] }, light: { bg: "#f7f8f3", ink: "#161a12", acc: "#086043", inkOn: "#ffffff", status: ["#3e5d00", "#635400", "#ad0000", "#0054a2"] } } },
            { id: "second-hue", name: "A second hue for paper", desc: "Indigo #3d34e2 on the light ground, emerald kept in dark.", theory: "Indigo is the one family the status set never uses, so act and status separate completely and the eye classifies faster (Hick); the cost is a different accent hue per theme, which is a second brand colour that the one-accent decision did not take.", flag: "Touches decision 9: one accent hue read across both themes", demo: { dark: { bg: "#12140f", ink: "#e6ead9", acc: "#10b981", inkOn: "#04150e", status: ["#9ae600", "#e6c300", "#ff6b6b", "#6bb8ff"] }, light: { bg: "#f7f8f3", ink: "#161a12", acc: "#3d34e2", inkOn: "#ffffff", status: ["#3e5d00", "#635400", "#ad0000", "#0054a2"] } } },
            { id: "ink-actions", name: "Ink actions, colour for status only", desc: "The light face carries no accent: actions are ink, weight and rule.", theory: "The strongest contrast in the set (16.53:1) and nothing left for colour-blindness to lose (WCAG 1.4.1); finding an action becomes slower (Hick) and the product gives up its one memorable cue on the face that daylight reading uses.", flag: "Touches decision 8: an accent hue exists, so this face would carry none", demo: { dark: { bg: "#12140f", ink: "#e6ead9", acc: "#10b981", inkOn: "#04150e", status: ["#9ae600", "#e6c300", "#ff6b6b", "#6bb8ff"] }, light: { bg: "#f7f8f3", ink: "#161a12", acc: "#161a12", inkOn: "#ffffff", status: ["#3e5d00", "#635400", "#ad0000", "#0054a2"] } } },
            { id: "warm-paper", name: "Warm paper and ochre", desc: "Ground shifts to warm cream #fbf7ef with a deep ochre accent.", theory: "The calmest daylight surface, and it keeps both faces at one temperature; the ochre then sits beside the warning hue, so the main action pre-attends as caution before it is read.", flag: "Reopens decision 10: the light ground becomes #fbf7ef, not #f7f8f3", demo: { dark: { bg: "#12140f", ink: "#e6ead9", acc: "#10b981", inkOn: "#04150e", status: ["#9ae600", "#e6c300", "#ff6b6b", "#6bb8ff"] }, light: { bg: "#fbf7ef", ink: "#161a12", acc: "#7a4800", inkOn: "#ffffff", status: ["#3e5d00", "#635400", "#ad0000", "#0054a2"] } } },
          ],
        },
        {
          id: "status",
          title: "The status palette",
          scope: "both",
          question: "How should accepted, wrong, warning and information be encoded?",
          why:
            "The judge produces exactly these four states on every submission. They are the most repeated " +
            "colour decision in the product, and the one where colour-alone encoding fails the most users.",
          current: "Green / amber / red / blue, one token each, described as \"judgement states only\".",
          kind: "palette",
          mode: "single",
          options: [
            { id: "default", name: "Conventional RAGB", desc: "Green accepted, amber warning, red failure, blue info.", theory: "Matches every other judge and every traffic light (Jakob's law). ~8% of men cannot separate the red/green pair reliably.", demo: { colors: ["#9ae600", "#e6c300", "#ff6b6b", "#6bb8ff"] } },
            { id: "okabe", name: "Okabe–Ito colour-blind safe", desc: "Blue, vermillion, bluish-green, orange, sky blue.", theory: "Engineered for deuteranopia and protanopia; less conventional, so each state needs its label even more.", demo: { colors: ["#0072b2", "#d55e00", "#009e73", "#e69f00"] } },
            { id: "mono", name: "Monochrome + icon + label", desc: "One ink, distinct glyphs and words per state.", theory: "Passes colour independence completely and survives monochrome print; scanning a long verdict table becomes slower because colour no longer pre-attends.", demo: { colors: ["#1b1a17", "#4a4a4a", "#767676", "#a0a0a0"] } },
            { id: "dual", name: "Conventional hue + glyph", desc: "RAGB, always accompanied by a shape.", theory: "The recommended pairing: fast pre-attention from colour, redundancy for colour-blind and greyscale readers (WCAG 1.4.1)." },
            { id: "thai", name: "Thai-traditional coding", desc: "Hues borrowed from Thai auspicious/inauspicious conventions.", demo: { colors: ["#d8c98a", "#e8b64d", "#f08a8a", "#8ab6f0"] }, theory: "Culturally resonant for a Thai-first product; inauspicious colours carry religious weight that a wrong answer should not.", flag: "Colour meaning is locale-specific and would need a source; no such mapping exists in the repo" },
            { id: "custom", name: "Custom set", desc: "Four hues chosen and contrast-tested by hand.", demo: { colors: ["#a8e05f", "#e9cf5c", "#ff9a9a", "#8fd0ff"] }, theory: "Only worth it if the brand must not look like any existing judge; requires measurement, not taste." },
          ],
        },
        {
          id: "contrast",
          title: "Contrast floor",
          scope: "both",
          question: "What minimum contrast does every text style have to meet?",
          why:
            "Contrast is measurable, so this is the one visual decision that can be enforced by a gate. " +
            "It also caps how subtle the palette is allowed to be: a muted grey that fails is not a style, it is a defect.",
          current: "15.41:1 body, above AAA; muted text is the risk area and is not stated as a floor.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "aa", name: "WCAG AA (4.5:1 / 3:1)", desc: "The legal and conventional baseline.", theory: "Meets the standard most institutions audit against; leaves room for a genuinely quiet muted tone." },
            { id: "aaa", name: "WCAG AAA (7:1 / 4.5:1)", desc: "Stricter body text floor.", theory: "Better for low-vision readers and classroom projectors; restricts tinted surfaces and \"faint\" labels almost entirely." },
            { id: "aa-body", name: "AA, with AAA body text", desc: "Body at 7:1, UI and large text at 3:1.", theory: "Spends the contrast budget where reading actually happens, which is the evidence-based reading of the guideline." },
            { id: "max", name: "Maximum (10:1+)", desc: "Everything near the ground's limit.", theory: "Unbeatable in bright rooms; flattens hierarchy because every element shouts, so structure must move to size and space." },
          ],
        },
        {
          id: "theme",
          title: "Light / dark policy",
          scope: "both",
          question: "Which themes exist, and who chooses?",
          why:
            "A theme is not one decision but two: which ground, and who decides. A user toggle doubles " +
            "the surfaces to test; following the OS costs nothing but takes the choice away.",
          current: "One theme only: layout.tsx sets data-theme=\"cms\" and nothing reads the OS preference.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "dark", name: "Dark only", desc: "One ground, no toggle.", theory: "One design to perfect and no flash-of-wrong-theme; readers who need light for astigmatism or daylight are refused." },
            { id: "light", name: "Light only", desc: "One light ground.", theory: "Best in bright classrooms and on projectors; the editor then needs its own dark panel, which is a second theme by stealth." },
            { id: "os", name: "Follow the OS", desc: "Two themes, selected by prefers-color-scheme.", theory: "Respects the setting the user already made elsewhere (Jakob's law); no in-product choice, so a shared lab machine cannot be personalised." },
            { id: "toggle", name: "OS default + user toggle", desc: "Follows the OS until the user overrides, then remembers.", theory: "The accessible default. Costs a second full theme, a storage key and a no-flash script." },
            { id: "toggle-only", name: "User toggle only", desc: "A visible switch, dark by default.", theory: "Makes the choice discoverable; a persistent switch in the header is one more control competing with the task." },
            { id: "per-page", name: "Per-surface themes", desc: "Statement light, editor and verdict dark.", theory: "Each surface gets its best reading conditions; the seam between them is the design problem, and printing or screenshotting spans both." },
            { id: "hc-mode", name: "Normal + dedicated high-contrast mode", desc: "A third theme with no mid-tones.", theory: "Serves low-vision users better than any tint; a third theme multiplies test surfaces and is usually left broken." },
          ],
        },
        {
          id: "colour-hierarchy",
          title: "What carries hierarchy: colour or structure?",
          scope: "both",
          question: "When two things differ in importance, how is that shown?",
          why:
            "This is the difference between a page that reads as a designed document and one that reads " +
            "as a colour-coded dashboard. It also decides whether the design survives greyscale printing.",
          current: "The shipped hierarchy leans on colour first: links, badges and buttons are told apart by hue before size or spacing.",
          kind: "hierarchy",
          mode: "single",
          options: [
            { id: "rules", name: "Rules and dividers", desc: "Structure comes from hairlines and grouping.", theory: "Precise and quiet; too many rules create a grid of boxes that competes with content (Tufte).", demo: { size: false, weight: false, color: false, spacing: false, rule: true } },
            { id: "tint", name: "Surface tints", desc: "Importance comes from a lighter or darker panel.", theory: "Groups by common region (Gestalt), the strongest grouping cue; tinted panels multiply until the page becomes a patchwork.", demo: { size: false, weight: false, color: true, spacing: false, rule: false } },
            { id: "accent-numbers", name: "Accent on the key number", desc: "Only the number or state is coloured.", theory: "Colour as pre-attention on the one datum that matters; safe, because decoration never wears the accent.", demo: { size: true, weight: false, color: true, spacing: false, rule: false } },
            { id: "type", name: "Type only", desc: "Size, weight and space do all the work.", theory: "The most robust choice: survives greyscale, dark mode and translation. Depends on a disciplined scale, and is invisible if the scale is timid.", demo: { size: true, weight: true, color: false, spacing: true, rule: false } },
            { id: "type-plus-rule", name: "Type plus one rule", desc: "A scale, plus a single hairline per section.", theory: "Gives scannable section anchors without boxing content; the current templates already lean this way.", demo: { size: true, weight: true, color: false, spacing: true, rule: true } },
            { id: "full", name: "Full palette hierarchy", desc: "Size, weight, tint, accent and rules together.", theory: "Maximum expressiveness, maximum noise. Every added channel is another thing that can contradict the others.", demo: { size: true, weight: true, color: true, spacing: true, rule: true } },
          ],
        },
      ],
    },
    {
      id: "type",
      title: "3 · Typography",
      intro:
        "Type is where this product's hardest constraint lives: Thai and Latin in the same line, plus " +
        "code. The current direction solves it with one family that covers both scripts, which is why " +
        "the rules below are unusually consequential.",
      dimensions: [
        {
          id: "pairing",
          title: "Type pairing strategy",
          scope: "both",
          question: "How many families, and what job does each do?",
          why:
            "Prose and code want different things: prose wants a comfortable reading rhythm, code wants " +
            "aligned columns. One family can do both if it is monospaced, at the cost of prose reading " +
            "speed; two families fix prose and add a pairing risk in Thai.",
          current: "One monospace family, Arundina Sans Mono, for every surface including prose and code.",
          kind: "typepair",
          mode: "single",
          options: [
            { id: "one-mono", name: "One mono everywhere", desc: "Arundina for prose, labels and code.", theory: "Columns align across Thai and Latin and the product has one unmistakable voice. Monospace prose reads measurably slower and costs ~10–15% more line length for the same text.", demo: { body: '"Arundina Sans Mono", monospace', code: '"Arundina Sans Mono", monospace' } },
            { id: "mono-sans", name: "Mono for code, sans for prose", desc: "A text sans carries reading; a mono carries code and numbers.", theory: "Best reading condition for prose and the conventional pairing (Jakob's law). Requires a Thai sans whose x-height and weight match the Latin, or bilingual lines wobble.", demo: { body: '"IBM Plex Sans", "Noto Sans Thai", sans-serif', code: '"JetBrains Mono", monospace' } },
            { id: "sans-only", name: "Sans for everything", desc: "No monospace at all; code set in a sans.", theory: "Maximum calm and the easiest Thai coverage; code columns stop aligning, which breaks indentation legibility in a judge." },
            { id: "serif-sans", name: "Serif prose, sans UI", desc: "A reading serif for statements, sans for controls.", theory: "Strong editorial authority and the best long-form reading; Thai serifs are rare and heavier, and a judge page is not a magazine." },
            { id: "serif-mono", name: "Serif prose, mono code", desc: "Two families, no sans.", theory: "Distinctive and bookish; controls have to borrow one of the two, and a serif button reads as a link rather than an action." },
            { id: "mono-serif", name: "Mono UI, serif statement", desc: "Monospace chrome, serif only inside the statement body.", theory: "Gives the statement its best reading experience while keeping the tool terse. The seam is visible every time a statement is quoted in a card." },
            { id: "three", name: "Three families", desc: "Display, text and code each have a face.", theory: "Maximum control of hierarchy; three families is the point where load time, licensing and Thai matching become a project of their own." },
          ],
        },
        {
          id: "latin-face",
          title: "Latin text face",
          scope: "both",
          question: "Which family sets Latin prose and UI?",
          why:
            "This face is on every screen. It has to survive 12 px labels, 16 px table cells, Thai " +
            "sitting beside it, and code in the same column. The candidates below are the realistic ones, " +
            "not the full universe of typefaces.",
          current: "Arundina Sans Mono 400, one weight only.",
          kind: "type",
          mode: "single",
          options: [
            { id: "arundina", name: "Arundina Sans Mono", desc: "Thai + Latin monospace, GPL-2+, self-hosted.", theory: "One family for both scripts guarantees identical advance widths, which is exactly what bilingual tables need. Only one weight (400), so hierarchy must come from size and spacing.", demo: { stack: '"Arundina Sans Mono", monospace', weight: 400, size: 16 } },
            { id: "jetbrains", name: "JetBrains Mono", desc: "Latin-only coding mono, five weights.", theory: "Excellent at code sizes and a familiar developer signal; adds a second Thai family and breaks the one-column guarantee unless the pair is metric-matched.", demo: { stack: '"JetBrains Mono", monospace', weight: 400, size: 16 } },
            { id: "plex-mono", name: "IBM Plex Mono", desc: "Latin-only, humanist mono with a matching sans.", theory: "Built as a family system, so pairing is defensible; still says `code` on prose, and Thai needs Plex Sans Thai beside it.", demo: { stack: '"IBM Plex Mono", monospace', weight: 400, size: 16 } },
            { id: "commit", name: "Commit Mono", desc: "Neutral coding mono, OFL.", theory: "Very even texture and good at small sizes; newer and less proven in Thai-adjacent contexts, and still Latin-only.", demo: { stack: '"Commit Mono", "JetBrains Mono", monospace', weight: 400, size: 16 } },
            { id: "inter", name: "Inter", desc: "Neutral UI sans, variable.", theory: "The de-facto product sans: superb at UI sizes and widely recognised. Reads as \"every app\", and its tall x-height crowds Thai on the same line.", demo: { stack: '"Inter", sans-serif', weight: 400, size: 16 } },
            { id: "plex-sans", name: "IBM Plex Sans", desc: "Humanist sans with a full script family.", theory: "Pairs with Plex Thai by design and keeps a little warmth; less distinctive than Inter and slightly wider.", demo: { stack: '"IBM Plex Sans", sans-serif', weight: 400, size: 16 } },
            { id: "source-sans", name: "Source Sans 3", desc: "Workhorse humanist sans.", theory: "Excellent legibility and a small file; generic enough that identity must come from elsewhere.", demo: { stack: '"Source Sans 3", sans-serif', weight: 400, size: 16 } },
            { id: "atkinson", name: "Atkinson Hyperlegible", desc: "Designed for low vision.", theory: "Measurably better letter discrimination for low-vision readers; stylistically distinctive and only four weights, and Thai is not covered.", demo: { stack: '"Atkinson Hyperlegible", sans-serif', weight: 400, size: 16 } },
            { id: "system", name: "System UI stack", desc: "Whatever the OS ships.", theory: "Zero download, native rendering and instant first paint; no control over Thai metrics, and the product looks different on every device.", demo: { stack: 'system-ui, sans-serif', weight: 400, size: 16 } },
          ],
        },
        {
          id: "thai-face",
          title: "Thai face and the bilingual relationship",
          scope: "both",
          question: "Which Thai family, and how is it paired with Latin?",
          why:
            "Thai is the majority locale in the classroom this serves, so this is not a fallback face: it " +
            "is the primary reading experience, and its loop style, weight and line-height set the page.",
          current: "Arundina covers Thai itself, so no pairing exists.",
          kind: "type",
          mode: "single",
          options: [
            { id: "arundina", name: "Same family (Arundina)", desc: "One file covers both scripts.", theory: "Guarantees equal advance widths and identical weight, which is the current direction's core promise. Caps the design at one weight.", demo: { stack: '"Arundina Sans Mono", monospace', weight: 400, size: 16 } },
            { id: "noto", name: "Noto Sans Thai", desc: "Google's comprehensive Thai sans.", theory: "Lowest risk of a missing glyph and a good match for neutral Latin sans; very widely seen, so it carries no identity.", demo: { stack: '"Noto Sans Thai", sans-serif', weight: 400, size: 16 } },
            { id: "plex-thai", name: "IBM Plex Sans Thai", desc: "Pairs with Plex Latin by construction.", theory: "The most defensible two-family pairing: shared skeleton, matching weights and no visual seam. Still loopless, which some Thai readers find less familiar.", demo: { stack: '"IBM Plex Sans Thai", sans-serif', weight: 400, size: 16 } },
            { id: "plex-loop", name: "IBM Plex Sans Thai Looped", desc: "Traditional looped forms.", theory: "Closer to Thai handwriting and textbook forms, which aids early readers; looped forms run taller and need more line-height.", demo: { stack: '"IBM Plex Sans Thai Looped", sans-serif', weight: 400, size: 16 } },
            { id: "sarabun", name: "Sarabun", desc: "The Thai government/education standard.", theory: "Maximum institutional familiarity (every Thai exam paper), loopless and compact; strongly coded as official document rather than product.", demo: { stack: '"Sarabun", sans-serif', weight: 400, size: 16 } },
            { id: "prompt", name: "Prompt", desc: "Geometric Thai + Latin family.", theory: "Modern and even-sized across scripts, which helps mixed lines; geometric forms reduce legibility at 12 px labels.", demo: { stack: '"Prompt", sans-serif', weight: 400, size: 16 } },
            { id: "trirong", name: "Trirong", desc: "Thai serif with Latin.", theory: "Authoritative and editorial for long statements; serif Thai at UI sizes is hard to read, so it would be confined to statement prose.", demo: { stack: '"Trirong", serif', weight: 400, size: 16 } },
            { id: "native", name: "Platform-native Thai", desc: "Let the OS render Thai, Latin falls back to the body face.", theory: "Zero bytes and familiar letterforms; mixed Thai/Latin lines lose column alignment entirely, which is the defect the current ADR exists to prevent.", flag: "Reopens the measured reason for shipping a Thai mono (ADR 0002 §1)" },
          ],
        },
        {
          id: "display-face",
          title: "The display family",
          scope: "both",
          question: "Which family sets the page titles, now that the text job is Inter and Prompt?",
          why:
            "Decision 16 recorded three families, and the display role was left open because it depends on the " +
            "other two: a display face has to sit beside Inter and Prompt at title sizes, and it has to cover Thai " +
            "or be paired with a Thai side. Titles are the one place a face can carry the product's voice without " +
            "touching a single reading line, which is why this is a family of its own rather than a weight.",
          current: "No display family exists: web/tokens.css sets headings in the same mono as body text.",
          kind: "display",
          mode: "single",
          options: [
            { id: "serif", name: "A serif for titles", desc: "Trirong sets titles in both scripts.", theory: "One serif family covers Thai and Latin, so the third family is one file pair used only above body size; a serif at title size carries editorial authority a grotesque cannot, and its heaviness stops mattering once the size is large.", flag: "Touches decision 4: a serif title departs from the terminal idiom at the one place the eye lands first", demo: { title: "'Trirong', serif", thai: "'Trirong', serif" } },
            { id: "mono", name: "The mono for titles", desc: "Arundina Sans Mono sets titles in both scripts.", theory: "The shipped voice already has a display face and it is the mono: titles in the same family as the code read as terminal output, which matches the recorded era, and it costs no new file, but decision 16's three families then become two in practice.", flag: "One family would serve two roles: the display face and the code face would be the same file", demo: { title: "'Arundina Sans Mono', monospace", thai: "'Arundina Sans Mono', monospace" } },
            { id: "condensed", name: "A narrow grotesque", desc: "Archivo Narrow sets Latin titles, Prompt sets Thai ones.", theory: "A condensed face fits a long title into one line, which is what a title is for; Thai cannot condense, because vowels and tone marks stack vertically, so the two scripts stop sharing a display voice.", flag: "Thai has no condensed companion: the two scripts would not share a display voice", demo: { title: "'Archivo Narrow', sans-serif", thai: "'Prompt', sans-serif" } },
            { id: "no-third", name: "No third family", desc: "Inter and Prompt set titles at heading size.", theory: "Fewest files and fewest joins, and the title ranks by size and weight alone, which the recorded hierarchy decision already supports; it contradicts the three-family answer, which is the cost rather than a side effect.", flag: "Reopens decision 16: three families becomes two", demo: { title: "'Inter', sans-serif", thai: "'Prompt', sans-serif" } },
          ],
        },
        {
          id: "scale",
          title: "Type scale ratio",
          scope: "both",
          question: "How far apart are the type sizes?",
          why:
            "A scale is what makes hierarchy look intentional. Ratios under ~1.15 produce sizes that read " +
            "as mistakes; large ratios waste vertical space and make a dense task page feel like a landing page.",
          current: "The shipped sizes are 11, 12, 14, 17 and 22 px — a hand-picked set rather than a ratio, and the body size is 14 px while the record asks for 16.",
          kind: "scale",
          mode: "single",
          options: [
            { id: "1.125", name: "1.125 (major second)", desc: "Very tight steps.", theory: "Lets many levels coexist in a small space, which suits dense tables; adjacent steps are hard to tell apart, so hierarchy needs weight as well.", demo: { base: 16, ratio: 1.125 } },
            { id: "1.2", name: "1.2 (minor third)", desc: "Compact and common in product UI.", theory: "Enough separation for labels, body and headings without eating space; the safest choice for a data-dense learner surface.", demo: { base: 16, ratio: 1.2 } },
            { id: "1.25", name: "1.25 (major third)", desc: "The default editorial-web scale.", theory: "Clearly readable levels and still compact; at small base sizes the top of the scale is only ~2×, which keeps statements calm.", demo: { base: 16, ratio: 1.25 } },
            { id: "1.333", name: "1.333 (perfect fourth)", desc: "Strong display contrast.", theory: "Confident headings and good scanning; five steps already exceed 3×, so the scale has to be capped on small screens.", demo: { base: 16, ratio: 1.333 } },
            { id: "1.414", name: "1.414 (augmented fourth)", desc: "Large jumps.", theory: "Very clear hierarchy at a glance; body sizes below the top jump feel disconnected, and Thai headings need extra leading at these sizes.", demo: { base: 16, ratio: 1.414 } },
            { id: "1.5", name: "1.5 (perfect fifth)", desc: "Poster-like contrast.", theory: "Works for a marketing home page, not for a task list where a card title and its metadata must sit close together.", demo: { base: 16, ratio: 1.5 } },
            { id: "1.618", name: "1.618 (golden)", desc: "Two or three levels only.", theory: "Aesthetically pleasing in isolation and famously hard to apply to five UI levels; usually becomes a two-size system with fixed exceptions.", demo: { base: 16, ratio: 1.618 } },
            { id: "fixed", name: "Fixed pixel steps", desc: "11 / 12 / 14 / 17 / 22, hand-picked.", theory: "The current tokens. Total control and no ratio to defend; it drifts as soon as a new level is needed.", demo: { base: 16, ratio: 1.18 } },
          ],
        },
        {
          id: "base-size",
          title: "Base body size",
          scope: "both",
          question: "What size is body text at 100% zoom?",
          why:
            "This sets the density of every page and whether a phone zooms on focus. Under 16 px, iOS " +
            "Safari magnifies inputs; over 16 px, dense tables stop fitting. Thai wants a little more than " +
            "Latin at the same optical size.",
          current: "14 px, with 12 px and 11 px steps below it.",
          kind: "type",
          mode: "single",
          options: [
            { id: "13", name: "13 px", desc: "Compact, desktop-first.", theory: "Fits more rows and matches IDE chrome; below the iOS input threshold and small for Thai diacritics.", demo: { stack: '"Arundina Sans Mono", monospace', size: 13, weight: 400 } },
            { id: "14", name: "14 px", desc: "The current base.", theory: "A common dev-tool size and a good density compromise; Thai at 14 px needs the 1.7 leading to stay legible.", demo: { stack: '"Arundina Sans Mono", monospace', size: 14, weight: 400 } },
            { id: "15", name: "15 px", desc: "Halfway to the web default.", theory: "Noticeably easier for long statements while still fitting three columns; an unusual size that no framework defaults to.", demo: { stack: '"IBM Plex Sans", sans-serif', size: 15, weight: 400 } },
            { id: "16", name: "16 px", desc: "The web default.", theory: "Avoids mobile input zoom and is the most legible common size; increases scroll length by roughly 15% against 14 px.", demo: { stack: '"IBM Plex Sans", sans-serif', size: 16, weight: 400 } },
            { id: "17", name: "17 px", desc: "Reading-first.", theory: "Comfortable for prose and classroom projectors; makes dense metadata rows feel oversized.", demo: { stack: '"IBM Plex Sans", sans-serif', size: 17, weight: 400 } },
            { id: "18", name: "18 px", desc: "Large-print baseline.", theory: "Strong accessibility default for a young audience; a task list at this size shows very few rows.", demo: { stack: '"IBM Plex Sans", sans-serif', size: 18, weight: 400 } },
            { id: "fluid", name: "Fluid clamp", desc: "Scales with viewport between two bounds.", theory: "Fits phone and desktop without a breakpoint jump; harder to reason about with Thai line-height and with a user's own text-size setting.", demo: { stack: '"IBM Plex Sans", sans-serif', size: 16, weight: 400 } },
          ],
        },
        {
          id: "measure",
          title: "Line length for prose",
          scope: "both",
          question: "How wide is a statement paragraph allowed to get?",
          why:
            "Reading speed peaks around 45–75 characters and falls off after ~80. A judge statement is " +
            "technical prose read carefully, so the wrong measure is a comprehension cost paid on every task.",
          current: "The whole page is capped at max-w-5xl (~1024 px), so prose runs to ~110 characters at 14 px.",
          kind: "width",
          mode: "single",
          options: [
            { id: "50", name: "50 ch", desc: "Narrow column.", theory: "Very comfortable return sweep and a book-like feel; wastes horizontal space beside a code panel and increases scrolling.", demo: { ch: 50 } },
            { id: "60", name: "60 ch", desc: "Below the classic optimum.", theory: "Easy to track for slower readers and on phones; a little choppy for technical sentences with formulae.", demo: { ch: 60 } },
            { id: "66", name: "66 ch", desc: "Bringhurst's ideal.", theory: "The most cited optimum for book prose; a sound default for statements, and leaves room for a margin note.", demo: { ch: 66 } },
            { id: "72", name: "72 ch", desc: "Upper end of comfortable.", theory: "Fits more technical text per screen without measurable loss for most readers; the limit for careful reading.", demo: { ch: 72 } },
            { id: "80", name: "80 ch", desc: "Editor width.", theory: "Matches code line length and makes the page feel like an IDE; prose comprehension starts to drop for long paragraphs.", demo: { ch: 80 } },
            { id: "full", name: "Full container width", desc: "Whatever the page allows.", theory: "Best use of a wide screen for tables and verdict grids; prose becomes hard to track and the current templates already suffer from it.", demo: { ch: 110 } },
          ],
        },
        {
          id: "hierarchy",
          title: "How hierarchy is expressed",
          scope: "both",
          question: "When two text elements differ in rank, what changes?",
          why:
            "With one weight available (the current font), hierarchy can only come from size, space and " +
            "colour. That constraint has to be designed around, not ignored.",
          current: "Size, weight 600 labels, and opacity-based muted text.",
          kind: "hierarchy",
          mode: "single",
          options: [
            { id: "size", name: "Size only", desc: "Three or four sizes, one weight.", theory: "The most robust channel: survives greyscale, translation and font fallback. Weak at small differences, so the scale has to be disciplined.", demo: { size: true, weight: false, color: false, spacing: false, rule: false } },
            { id: "weight", name: "Weight only", desc: "One size, several weights.", theory: "Compact and elegant, and works well for Thai (no case to lean on). Needs a family with real weights; Arundina has one.", demo: { size: false, weight: true, color: false, spacing: false, rule: false } },
            { id: "spacing", name: "Space and grouping", desc: "Same type, separated by whitespace.", theory: "Pure Gestalt proximity: groups read without any styling. Costs vertical space and fails when content is dense.", demo: { size: false, weight: false, color: false, spacing: true, rule: false } },
            { id: "muted", name: "Ink vs muted ink", desc: "Primary text and a lower-contrast secondary.", theory: "Fast scanning and a quiet surface; muted text is the most common contrast failure, and it loses meaning in forced-colours mode.", demo: { size: false, weight: false, color: true, spacing: false, rule: false } },
            { id: "size-space", name: "Size + space", desc: "The classic editorial pair.", theory: "Works without colour and without extra weights, which fits a one-weight Thai mono; the page reads as a document rather than a UI.", demo: { size: true, weight: false, color: false, spacing: true, rule: false } },
            { id: "all", name: "Size + weight + ink + space", desc: "Every channel at once.", theory: "Maximum legibility of rank; easiest to overdo, and each channel needs its own rule or the system drifts.", demo: { size: true, weight: true, color: true, spacing: true, rule: false } },
            { id: "markers", name: "Markers and labels", desc: "Eyebrow labels, numbers, rules.", theory: "Adds a navigable skeleton (useful for long statements); marker text is extra content to translate and can read as decoration.", demo: { size: true, weight: true, color: false, spacing: true, rule: true } },
          ],
        },
        {
          id: "numerals",
          title: "Number style",
          scope: "both",
          question: "How are digits set in limits, tables and verdicts, given that the recorded face cannot slash a zero by feature?",
          why:
            "Measured in the font files themselves, none of the candidate text faces carries a `zero` feature, so a slashed " +
            "digit cannot be switched on in Inter. A mono does carry it as its own glyph: Commit Mono slashes its zero and " +
            "JetBrains Mono dots its. That leaves four things that can actually be built, and the choice is between a seam " +
            "inside a line and an ambiguous zero.",
          current: "No numeric variant is set in the shipped tokens, so digits take the face default.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "mono-slashed", name: "Mono digits, slashed zero", desc: "Verdict numbers are set in Commit Mono, which slashes its zero.", theory: "Equal-width digits hold the column and the slash separates 0 from O where ids appear; the cost is a seam inside a line, because the words stay in Inter and the digits do not.", demo: { family: "'Commit Mono', monospace", variant: "tabular-nums lining-nums" } },
            { id: "inter-plain", name: "Inter digits, plain zero", desc: "One face for words and numbers.", theory: "Nothing looks borrowed and every line is one texture; the O/0 ambiguity stays, so it has to be handled in the content and in the code face.", demo: { family: "inherit", variant: "tabular-nums lining-nums" } },
            { id: "mono-dotted", name: "Mono digits, dotted zero", desc: "Verdict numbers are set in JetBrains Mono, which dots its zero.", theory: "The same column and the same seam, with a mark that is quieter than a slash and therefore less likely to read as a glyph in a time value.", demo: { family: "'JetBrains Mono', monospace", variant: "tabular-nums lining-nums" } },
            { id: "none", name: "No numeric variant", desc: "Whatever the face does by default.", theory: "Nothing to set and nothing to maintain; digits go proportional in Inter, so a column of times stops aligning, which is the defect this dimension exists to prevent.", demo: { family: "inherit", variant: "normal" } },
          ],
        },
        {
          id: "code-face",
          title: "Code relative to prose",
          scope: "learner",
          question: "How is inline code and the editor visually separated from prose?",
          why:
            "A judge constantly mixes prose and code in the same sentence. If they share a face and size, " +
            "the reader has to parse which is which; if they differ too much, the line wobbles.",
          current: "The shipped editor sets code in a mono face inside a tinted panel, and prose elsewhere; the difference is a family swap plus a background.",
          kind: "typepair",
          mode: "single",
          options: [
            { id: "same", name: "Same face, same size", desc: "One stream of text.", theory: "Zero seam and perfect baseline alignment; the reader gets no cue that `n <= 1000` is code, which slows parsing of statements.", demo: { body: '"Arundina Sans Mono", monospace', code: '"Arundina Sans Mono", monospace' } },
            { id: "smaller", name: "Same face, 0.9 size", desc: "Code slightly smaller.", theory: "A subtle but reliable cue and keeps the line height; 90% is the smallest step that still reads as deliberate.", demo: { body: '"Arundina Sans Mono", monospace', code: '"Arundina Sans Mono", monospace' } },
            { id: "distinct", name: "Distinct mono on tinted ground", desc: "Code gets its own family and a background.", theory: "Unambiguous parsing and the strongest cue; tinted inline code multiplies visual noise in a paragraph with five identifiers.", demo: { body: '"IBM Plex Sans", sans-serif', code: '"JetBrains Mono", monospace' } },
            { id: "block-only", name: "Inline code stays prose; blocks get a panel", desc: "Only multi-line code is styled as code.", theory: "Keeps prose calm and reserves the code treatment for what is really code; inline identifiers then rely on the reader's knowledge, which is fair for the audience.", demo: { body: '"IBM Plex Sans", sans-serif', code: '"JetBrains Mono", monospace' } },
          ],
        },
      ],
    },
    {
      id: "layout",
      title: "4 · Layout and information architecture",
      intro:
        "Layout decides what a learner sees without scrolling and what they must remember. The shipped " +
        "app is a single centred column with a top bar; every option below is a different answer to " +
        "where does the next action live.",
      dimensions: [
        {
          id: "shell",
          title: "The app shell",
          scope: "both",
          question: "What surrounds every page?",
          why:
            "The shell is the only navigation a learner learns once. It also fixes how much horizontal " +
            "room content gets, so choosing it late means re-laying-out every page.",
          current: "A centred top navbar with the curriculum, task list, sign-in and language, max 1024 px.",
          kind: "shell",
          mode: "single",
          options: [
            { id: "top", name: "Top bar only", desc: "One header line, one centred column.", theory: "Lowest chrome cost and a calm reading surface; navigation disappears on long pages and there is nowhere for secondary links to live.", demo: { type: "top" } },
            { id: "top-side", name: "Top bar + left sidebar", desc: "Global nav on top, section nav at left.", theory: "Keeps the map visible while reading (recognition over recall); costs 200–240 px of width, which hurts a statement beside a code panel.", demo: { type: "top-side" } },
            { id: "top-rail", name: "Top bar + right rail", desc: "Reading column plus a rail for contents or status.", theory: "Fits a statement page perfectly (section outline, limits, submit); the rail is usually empty on list pages, which reads as a hole.", demo: { type: "top-rail" } },
            { id: "icon-rail", name: "Icon rail + top bar", desc: "A narrow icon-only navigation strip.", theory: "Very compact and familiar from IDEs; icon-only labels fail recognition for new users and need tooltips, which touch users cannot get.", demo: { type: "icon-rail" } },
            { id: "dual", name: "Dual sidebar", desc: "Global rail plus a contextual sidebar.", theory: "Scales to a large admin surface without crowding the top bar; two left edges is a lot of width and a lot of visual weight on a learner page.", demo: { type: "dual" } },
            { id: "centered", name: "Centred card on a field", desc: "A single card floating on a tinted ground.", theory: "Focuses one task and makes the product feel finished; wastes screen on desktop and makes navigation feel temporary.", demo: { type: "centered" } },
            { id: "full", name: "Full-bleed workspace", desc: "No page margin; panes to the edges.", theory: "Maximum data per screen, ideal for an editor and verdict grid; prose suffers and the product stops feeling like a document.", demo: { type: "full" } },
            { id: "split", name: "Persistent split pane", desc: "Statement left, editor right, always.", theory: "Removes the back-and-forth between reading and writing (split-attention), which is the core loop. On a laptop each pane is narrow, and on a phone it collapses to tabs anyway.", demo: { type: "split" } },
          ],
        },
        {
          id: "width",
          title: "Content width",
          scope: "both",
          question: "How wide is the working column?",
          why:
            "Width is a joint decision between reading and tables. Too narrow and a verdict table scrolls; " +
            "too wide and prose becomes unreadable. The current 1024 px cap gives prose a ~110-character line.",
          current: "max-w-5xl, 1024 px.",
          kind: "width",
          mode: "single",
          options: [
            { id: "640", name: "640 px", desc: "Single narrow column.", theory: "Best prose measure at 16 px and dead simple responsive behaviour; a verdict table needs horizontal scroll or a restyle.", demo: { ch: 55 } },
            { id: "720", name: "720 px", desc: "Book page.", theory: "Comfortable prose and room for a sample pair side by side; still not enough for a five-column table.", demo: { ch: 62 } },
            { id: "768", name: "768 px", desc: "Tablet portrait.", theory: "The usual breakpoint and a good statement width; leaves a laptop screen half empty.", demo: { ch: 66 } },
            { id: "896", name: "896 px", desc: "Wide document.", theory: "Fits prose plus a margin note or a small panel; the first width where tables stop feeling cramped.", demo: { ch: 76 } },
            { id: "1024", name: "1024 px", desc: "The current cap.", theory: "Fits tables and two columns; prose runs long, so it needs an inner measure cap to be readable.", demo: { ch: 90 } },
            { id: "1152", name: "1152 px", desc: "Wide workspace.", theory: "Enough for statement + editor + verdict without tabs; every prose block must then be constrained separately or reading suffers.", demo: { ch: 100 } },
            { id: "1280", name: "1280 px", desc: "Desktop-first.", theory: "Best for the judge workspace and the admin tables; on a 13-inch laptop it is essentially full-bleed.", demo: { ch: 110 } },
            { id: "fluid", name: "Fluid with a measure cap", desc: "Container grows, prose caps at ~70 ch.", theory: "Spends the width on tables and panes while protecting reading; needs two width rules, which is more system than a single max-width.", demo: { ch: 88 } },
          ],
        },
        {
          id: "grid",
          title: "Page grid",
          scope: "both",
          question: "What underlying grid do pages snap to?",
          why:
            "A grid is why separate pages look like one product. It also decides whether a new component " +
            "fits without a bespoke margin.",
          current: "Tailwind utilities; no declared grid or baseline.",
          kind: "grid",
          mode: "single",
          options: [
            { id: "single", name: "Single column", desc: "One stack, fixed gaps.", theory: "The simplest system that can still look designed; gives no help placing side-by-side content, so ad-hoc flex layouts appear.", demo: { cols: 1 } },
            { id: "12", name: "12-column grid", desc: "Standard responsive grid.", theory: "Maximum flexibility for cards, rails and tables; a 12-column grid invites spanning decisions that then drift page to page.", demo: { cols: 12 } },
            { id: "8pt", name: "8-point baseline grid", desc: "Every vertical step is a multiple of 8.", theory: "Makes vertical rhythm consistent across components and is easy to lint; Thai line-height (1.7 at 14 px = 23.8 px) does not land on an 8 px multiple, so the two systems fight.", demo: { cols: 8 } },
            { id: "editorial", name: "Asymmetric editorial", desc: "A wide main column and a narrow margin.", theory: "Excellent for long statements with notes, limits and sources; unusual for an app and hard to fill on every page.", demo: { cols: 3 } },
            { id: "cards", name: "Card grid", desc: "Three or four equal cards per row.", theory: "Scannable and modular for a task bank; cards equalise importance, which flattens a sequence that is genuinely ordered.", demo: { cols: 3 } },
            { id: "masonry", name: "Masonry", desc: "Variable-height tiles.", theory: "Packs varied content efficiently; destroys the reading order that a curriculum depends on, and keyboard order becomes unpredictable.", demo: { cols: 4 } },
          ],
        },
        {
          id: "density",
          title: "Density",
          scope: "both",
          question: "How much vertical air does the interface use?",
          why:
            "Density is a trade between rows per screen and perceived calm. On a task list, density is " +
            "the difference between scrolling twice and scrolling once; on a statement, air is comprehension.",
          current: "p-4 cards, gap-4, 14 px body, 1.7 line-height.",
          kind: "density",
          mode: "single",
          options: [
            { id: "compact", name: "Compact", desc: "32 px rows, 12 px padding.", theory: "Maximum information per screen, best for a bank of hundreds of tasks and for admins; reads as a tool and raises mis-click risk (Fitts, target size).", demo: { row: 32 } },
            { id: "comfortable", name: "Comfortable", desc: "44 px rows, 16 px padding.", theory: "Meets the 44 px touch-target guidance while fitting a reasonable number of rows; the safe default.", demo: { row: 44 } },
            { id: "spacious", name: "Spacious", desc: "56 px rows, 24 px padding.", theory: "Calm and easy to hit; a 20-task list becomes two screens, and scanning slows because fewer items are visible at once.", demo: { row: 56 } },
            { id: "statement-air", name: "Dense lists, airy statements", desc: "Two densities by content type.", theory: "Gives each surface its best regime: scanning lists tightly and reading prose calmly. Requires two documented density tokens, not one global padding.", demo: { row: 44 } },
            { id: "toggle", name: "User-selectable density", desc: "Compact / comfortable control.", theory: "Serves both the power user and the projector; a third preference to store, test and translate, and it must not break the statement measure.", demo: { row: 36 } },
          ],
        },
        {
          id: "nav-ia",
          title: "Top-level navigation",
          scope: "learner",
          question: "Which destinations exist at the first level, and how are they presented?",
          why:
            "Every top-level item is a permanent claim on attention. Hick's law says each extra item slows " +
            "every visit a little; hiding items behind a menu trades that for discoverability.",
          current: "Three links: curriculum, all tasks, sign in — plus a language link and a level meter.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "three", name: "Three plain links", desc: "Curriculum · Tasks · Progress.", theory: "The smallest honest map, and the current shape. Little room for future surfaces without a redesign." },
            { id: "five", name: "Five plain links", desc: "Curriculum · Tasks · Progress · Hints · Profile.", theory: "Everything reachable in one click; five is where a header starts to feel like a menu bar on a laptop." },
            { id: "sidebar", name: "Sidebar tree", desc: "Tracks and stages always visible at left.", theory: "Persistent context and excellent recognition (the learner sees where they are); costs width on the very pages that need it most." },
            { id: "search", name: "Search-first", desc: "A prominent task search, with destinations secondary.", theory: "Matches information-scent behaviour for users who know what they want; a beginner with no task name has nothing to type." },
            { id: "hub", name: "Hub page", desc: "One home page links to every area.", theory: "Keeps the header tiny and gives each area a designed entry; adds one step to every navigation and encourages a boring home page." },
            { id: "breadcrumb", name: "Breadcrumb-led", desc: "The current path is the primary navigation.", theory: "Strong for deep hierarchies (track → stage → topic → task) and for returning to a level; does not help moving sideways." },
            { id: "palette", name: "Command palette", desc: "One keyboard shortcut opens everything.", theory: "Fastest possible navigation for experts and it scales without a bigger header; invisible to anyone who does not already know the shortcut, which is most of the audience." },
          ],
        },
        {
          id: "home",
          title: "What the home page leads with",
          scope: "learner",
          question: "What is the first block on the curriculum page?",
          why:
            "The first screen answers one question. The bank's selection rule already knows the learner's " +
            "next task, so the choice is whether to lead with that, with the map, or with a status summary.",
          current: "Heading, lede, then every track and its stages — a map with done/total and one next task per stage.",
          kind: "homewire",
          mode: "single",
          options: [
            { id: "map", name: "The map", desc: "Tracks and stages, as today.", theory: "Orientation and honest scope: the learner sees the whole path. Nothing on the page says \"start here\", so a new learner must choose (Hick).", demo: { type: "map" } },
            { id: "continue", name: "Continue this task", desc: "One large card with the next task and a start button.", theory: "Zeigarnik plus Zeigarnik-adjacent goal gradient: the unfinished task is the strongest pull. Hides the curriculum from a returning learner who wants to browse.", demo: { type: "continue" } },
            { id: "map-continue", name: "Continue, then the map", desc: "One next-action card above the full path.", theory: "Both the pull and the orientation, in the order the learner needs them. Costs vertical space before the map.", demo: { type: "map-continue" } },
            { id: "dashboard", name: "Progress dashboard", desc: "Numbers first: solved, attempts, weakest topic.", theory: "Makes progress visible (goal gradient) and supports self-regulation; turns learning into metric-chasing, and the first screen becomes about the past rather than the next problem.", demo: { type: "dashboard" } },
            { id: "hero", name: "Brand hero + one action", desc: "A large introduction, then one call to action.", theory: "Strong first impression (aesthetic–usability) and a clear single action; repeats itself on every visit and delays the actual work.", demo: { type: "hero" } },
            { id: "daily", name: "Daily challenge", desc: "One task chosen for today, then the path.", theory: "A visit habit and a shared topic among classmates; arbitrary difficulty can land outside a learner's flow band, which is the failure mode.", demo: { type: "daily" } },
            { id: "search-first", name: "Search and filters", desc: "Find a task by topic or difficulty.", theory: "Best for a large bank and for teachers; the curriculum page stops teaching anything, and beginners do not know what to search for.", demo: { type: "search" } },
          ],
        },
        {
          id: "task-list",
          title: "How the task bank is presented",
          scope: "learner",
          question: "On /tasks, what form does the list take?",
          why:
            "This is the densest surface in the product and the one most likely to grow to hundreds of rows. " +
            "The form decides whether a learner compares tasks or reads them one by one.",
          current: "Rows grouped by stage, with title, difficulty and topic badges.",
          kind: "table",
          mode: "single",
          options: [
            { id: "table", name: "Table", desc: "Columns: task, difficulty, topics, status.", theory: "Best for comparison and scanning a long bank (tabular numerals, aligned columns); reads as an admin surface and hides descriptions.", demo: { type: "table" } },
            { id: "cards", name: "Card grid", desc: "A card per task.", theory: "Inviting and readable, good for a curated bank of tens; at hundreds of items it becomes a wall and comparison is impossible.", demo: { type: "cards" } },
            { id: "rows", name: "List rows", desc: "One line per task with metadata at right.", theory: "Balances density and readability, and degrades well on mobile; the least distinctive option and the easiest to extend.", demo: { type: "rows" } },
            { id: "index", name: "Compact index", desc: "ID, title, difficulty only.", theory: "Maximum rows per screen and a reference-document feel; no topic or status cues, so it assumes the learner already knows the bank.", demo: { type: "index" } },
            { id: "kanban", name: "Kanban by stage", desc: "Columns per rung, cards move as solved.", theory: "Makes progression spatial and satisfying (goal gradient); horizontal scrolling on a phone and a lot of empty columns early on.", demo: { type: "kanban" } },
            { id: "tree", name: "Topic tree / map", desc: "A dependency map of topics.", theory: "Teaches the structure of the field, which is a genuine learning goal; unreadable at scale, and it implies prerequisites the bank does not actually encode.", demo: { type: "tree" } },
          ],
        },
      ],
    },
    {
      id: "shape",
      title: "5 · Space, shape and surface",
      intro:
        "These are the tokens that give a product its tactile signature. They are also the cheapest " +
        "to change and the easiest to make inconsistent, so each one needs one rule and no exceptions.",
      dimensions: [
        {
          id: "spacing",
          title: "Spacing scale",
          scope: "both",
          question: "What is the base unit for gaps and padding?",
          why:
            "A spacing scale is what stops every component inventing its own margin. The unit also has " +
            "to coexist with Thai line-height, which is not a neat multiple of 4.",
          current: "4 px base: 4 / 8 / 12 / 16 / 24 / 32.",
          kind: "spacing",
          mode: "single",
          options: [
            { id: "4", name: "4 px base", desc: "4 / 8 / 12 / 16 / 24 / 32.", theory: "Fine control for dense UI and the current scale. Small steps encourage tiny gaps that read as misalignment.", demo: { steps: [4, 8, 12, 16, 24, 32] } },
            { id: "8", name: "8 px base", desc: "8 / 16 / 24 / 32 / 48.", theory: "Fewer decisions and a visibly calmer rhythm; 8 px is too coarse for icon-to-label gaps and compact tables.", demo: { steps: [8, 16, 24, 32, 48] } },
            { id: "hybrid", name: "4/8 hybrid", desc: "4 px inside components, 8 px between them.", theory: "Gets small optical corrections and a calm macro rhythm; needs the rule written down or people pick the wrong one.", demo: { steps: [4, 8, 16, 24, 40] } },
            { id: "6", name: "6 px base", desc: "6 / 12 / 18 / 24 / 36.", theory: "Splits the difference and matches 1.5× line-heights; unusual enough that every framework default must be overridden.", demo: { steps: [6, 12, 18, 24, 36] } },
            { id: "fluid", name: "Fluid clamp spacing", desc: "Gaps scale with viewport.", theory: "One layout that breathes on both phone and desktop; spacing becomes unpredictable in tests and hard to reason about with fixed-height editors.", demo: { steps: [8, 14, 20, 28, 40] } },
          ],
        },
        {
          id: "radius",
          title: "Corner radius",
          scope: "both",
          question: "How round are surfaces and controls?",
          why:
            "Radius is read as personality before any word is. It also interacts with the border: the " +
            "same 1 px line looks precise at 0 and soft at 12.",
          current: "2 px everywhere.",
          kind: "shape",
          mode: "single",
          options: [
            { id: "0", name: "0 — square", desc: "No rounding.", theory: "Maximum precision and a strong grid; reads as a terminal or an instrument, and square targets feel smaller than they are.", demo: { radius: 0, border: 1, shadow: "none" } },
            { id: "2", name: "2 px", desc: "The current value.", theory: "Takes the harshness off a rectangle without announcing softness; at 1 px borders it reads as a printed rule.", demo: { radius: 2, border: 1, shadow: "none" } },
            { id: "4", name: "4 px", desc: "Subtle modern radius.", theory: "The default of most design systems: friendly and neutral. Signals \"product\" rather than \"tool\".", demo: { radius: 4, border: 1, shadow: "none" } },
            { id: "6", name: "6 px", desc: "Soft control radius.", theory: "Visibly friendly while keeping dense layouts tidy; cards at 6 px and inputs at 6 px blur the difference between container and control.", demo: { radius: 6, border: 1, shadow: "none" } },
            { id: "8", name: "8 px", desc: "Consumer-app softness.", theory: "Familiar from mobile apps (Jakob's law) and pleasant to touch; on a dense judge table it wastes corner pixels and fights the grid.", demo: { radius: 8, border: 1, shadow: "none" } },
            { id: "12", name: "12 px", desc: "Card-heavy softness.", theory: "Strongly signals consumer product; visually incompatible with 1 px hairlines, which then need to become 2 px or disappear.", demo: { radius: 12, border: 1, shadow: "none" } },
            { id: "16", name: "16 px", desc: "Very soft.", theory: "Pleasant in isolation and wasteful at row height; the curve starts to eat label space in small controls.", demo: { radius: 16, border: 1, shadow: "none" } },
            { id: "pill", name: "Full pill", desc: "Fully rounded controls.", theory: "Unmistakable affordance and a friendly, high-touch feel; pills imply a single decisive action, which is wrong for a filter chip and a sentence-long button.", demo: { radius: 999, border: 1, shadow: "none" } },
            { id: "mixed", name: "Mixed by role", desc: "0 for tables, 2 for inputs, 4 for cards, pill for badges.", theory: "Each shape carries meaning (a role-based grammar); four rules to remember and four chances to drift without a component library enforcing them.", demo: { radius: 4, border: 1, shadow: "none" } },
          ],
        },
        {
          id: "elevation",
          title: "Borders, depth and layering",
          scope: "both",
          question: "How is a surface separated from the one behind it?",
          why:
            "A judge page stacks statement, samples, editor and verdict. Separation is what keeps those " +
            "from blurring, and the method chosen here also decides whether the design survives on a projector.",
          current: "1 px borders, no shadows, surfaces differ by a few percent of lightness.",
          kind: "shape",
          mode: "single",
          options: [
            { id: "hairline", name: "1 px hairline", desc: "A line where a boundary matters.", theory: "Precise, prints well, costs almost no attention; many hairlines make a page look like a form.", demo: { radius: 2, border: 1, shadow: "none" } },
            { id: "thick", name: "2 px border", desc: "A visibly stronger rule.", theory: "Unambiguous grouping and a brutalist honesty about hit areas; competes with text weight and adds visual noise at scale.", demo: { radius: 2, border: 2, shadow: "none" } },
            { id: "tone", name: "Surface tone only", desc: "No lines, only a lighter panel.", theory: "Grouping by common region without clutter; on a dark ground the available lightness steps are few, so nested surfaces run out of room.", demo: { radius: 2, border: 0, shadow: "tone" } },
            { id: "soft", name: "Soft shadow", desc: "A low, diffuse shadow.", theory: "Reads as a physical layer and lifts the primary surface (aesthetic–usability); shadows are meaningless on a dark ground and cost paint time.", demo: { radius: 4, border: 0, shadow: "soft" } },
            { id: "layered", name: "Layered shadows", desc: "Two or three stacked shadows.", theory: "Convincing depth and a modern finish; the most expensive option to keep consistent across themes.", demo: { radius: 4, border: 0, shadow: "layered" } },
            { id: "hard", name: "Hard offset shadow", desc: "A solid block offset from the card.", theory: "Neo-brutalist and immediate, with a very clear affordance; loud, and it dates quickly.", demo: { radius: 2, border: 2, shadow: "hard" } },
            { id: "inset", name: "Inset well", desc: "Recessed surfaces for code and inputs.", theory: "Uses depth to say \"content sits inside here\" (perfect for an editor); inset shadows reduce text contrast at the edges.", demo: { radius: 2, border: 1, shadow: "inset" } },
            { id: "glow", name: "Accent glow", desc: "A coloured halo around active surfaces.", theory: "Draws the eye to the current pane without a border; glow is decoration that behaves like state, which confuses both.", demo: { radius: 2, border: 1, shadow: "glow" } },
          ],
        },
        {
          id: "texture",
          title: "Texture and ornament",
          scope: "both",
          question: "How much non-content visual material is allowed?",
          why:
            "Texture is the fastest way to give a product atmosphere and the fastest way to reduce text " +
            "contrast. On a judge, it also competes with the code, which is already a dense texture.",
          current: "No texture anywhere: every surface is a flat token colour, and the reduced-motion block exists but nothing on the page moves.",
          kind: "texture",
          mode: "single",
          options: [
            { id: "none", name: "None", desc: "Flat surfaces.", theory: "Maximum signal-to-noise and the current direction; can read as unfinished, and a flat dark page of text has no depth cues.", demo: { type: "none" } },
            { id: "noise", name: "Fine noise", desc: "A 2–4% grain over the ground.", theory: "Adds materiality and hides banding on gradients; grain behind small Thai text measurably softens edges.", demo: { type: "noise" } },
            { id: "grid", name: "Grid lines", desc: "A faint graph-paper grid.", theory: "Says \"engineering notebook\" and reinforces alignment; every line is a competing edge, which is fatal beside a table.", demo: { type: "grid" } },
            { id: "dots", name: "Dot matrix", desc: "A dot field on empty areas.", theory: "Lighter than a grid and clearly technical; dots read as clickable at small sizes, which is a false affordance.", demo: { type: "dots" } },
            { id: "scanlines", name: "Scanlines", desc: "Horizontal CRT lines.", theory: "Strong retro identity; direct contrast and legibility loss, and it makes the statement feel like a costume.", demo: { type: "scanlines" } },
            { id: "paper", name: "Paper grain", desc: "Fibrous light-ground texture.", theory: "Warm and editorial; with a light theme it is charming, with code it looks like a scanned page.", demo: { type: "paper" } },
            { id: "gradient", name: "Gradient wash", desc: "A slow tonal gradient across the ground.", theory: "Adds depth and a premium feel cheaply; large gradients band on 6-bit displays and can hurt contrast at one end.", demo: { type: "gradient" } },
            { id: "rules", name: "Ruled lines", desc: "Horizontal rules like a notebook.", theory: "Supports writing and reading rhythm, and evokes school; rules fight Thai's stacked marks unless the leading is generous.", demo: { type: "rules" } },
            { id: "illustration", name: "Spot illustrations", desc: "Drawn empty states and headers.", theory: "Lowers anxiety and humanises an empty page; illustration style is hard to keep consistent and can crowd a small screen.", demo: { type: "illustration" } },
          ],
        },
      ],
    },
    {
      id: "components",
      title: "6 · Components and controls",
      intro:
        "These are the decisions a component library would otherwise make for you. Each one is a " +
        "promise about how the same object behaves on every page, so each needs a written rule even " +
        "where the visual answer is obvious.",
      dimensions: [
        {
          id: "button-prominence",
          title: "Primary action treatment",
          scope: "both",
          question: "How does the one most important action look?",
          why:
            "A page should have one action that wins the eye (visual hierarchy). If two buttons look " +
            "equally strong, the learner has to read both labels, which costs a decision on every visit.",
          current: "daisyUI btn-primary: solid accent fill, dark ink, 2 px radius.",
          kind: "button",
          mode: "single",
          options: [
            { id: "solid", name: "Solid fill", desc: "Accent background, contrasting label.", theory: "Fastest to find (pre-attention) and unambiguous; a full-width solid bar can read as an alert rather than a choice.", demo: { style: "solid" } },
            { id: "tonal", name: "Tonal fill", desc: "A tinted background, accent text.", theory: "Strong but quieter than a solid fill, so it survives a page of cards; weaker contrast between primary and secondary, which must then differ by size or position.", demo: { style: "tonal" } },
            { id: "outline", name: "Outline", desc: "Border and accent label, transparent fill.", theory: "Calm and works on any ground; an outlined primary and an outlined input can look like the same kind of object.", demo: { style: "outline" } },
            { id: "ghost", name: "Ghost", desc: "No fill until hover.", theory: "Minimum visual weight and a very quiet surface; affordance is weak for touch, where hover never happens.", demo: { style: "ghost" } },
            { id: "link", name: "Link", desc: "Text with an underline or accent.", theory: "Perfect for low-stakes navigation and inline actions; indistinguishable from a hyperlink, which is exactly wrong for a irreversible submit.", demo: { style: "link" } },
            { id: "underline", name: "Underline only", desc: "A rule under the label, no container.", theory: "Editorial and restrained, and it survives greyscale; small targets, and it reads as a tab rather than an action.", demo: { style: "underline" } },
            { id: "icon", name: "Icon-led", desc: "A glyph carries the action, label secondary.", theory: "Compact and scannable for repeat users; unlabelled icons are the most common recognition failure, so the label must stay.", demo: { style: "icon" } },
          ],
        },
        {
          id: "button-form",
          title: "Button shape and size",
          scope: "both",
          question: "What physical form does a button take?",
          why:
            "Shape carries the implied weight of the action. It is also where Fitts's law bites: on a " +
            "phone the submit target is the single most important hit area in the product.",
          current: "The shipped buttons are daisyUI's default rectangle with a 2 px radius; no form rule distinguishes a primary action from a quiet one.",
          kind: "button",
          mode: "single",
          options: [
            { id: "rect", name: "Rectangular, small radius", desc: "The current shape.", theory: "Precise and dense; at 32 px height it is below the recommended touch target, which is fine with a mouse and wrong with a thumb.", demo: { style: "rect" } },
            { id: "pill", name: "Pill", desc: "Fully rounded.", theory: "Clearly tappable and friendly; a pill's curvature wastes horizontal space in a toolbar and reads as a chip next to filters.", demo: { style: "pill" } },
            { id: "square", name: "Square icon button", desc: "Equal width and height.", theory: "Perfect for a toolbar and very compact; unlabelled squares are guessing games without a tooltip.", demo: { style: "square" } },
            { id: "block", name: "Full-width block", desc: "The action spans the column.", theory: "Maximum target and an obvious next step at the end of a form (Fitts); on a desktop form it looks like a mobile pattern imported.", demo: { style: "block" } },
            { id: "prompt", name: "Terminal prompt", desc: "A `> run` line instead of a button.", theory: "Fits the operator metaphor and teaches the command-line idiom; it is not recognisable as a button to a first-time user and fails every affordance heuristic.", demo: { style: "prompt" } },
            { id: "split", name: "Split button", desc: "Run, with a caret for options.", theory: "Keeps the decisive action one click and the variants nearby; the caret is a small target (Fitts) and the pattern is unfamiliar outside enterprise tools.", demo: { style: "split" } },
            { id: "segmented", name: "Segmented control", desc: "Run / Test / Submit in one track.", theory: "Makes the three related actions a single object (Gestalt common region) and shows the current mode; three equal segments imply equal risk, which they are not.", demo: { style: "segmented" } },
          ],
        },
        {
          id: "input",
          title: "Text input style",
          scope: "both",
          question: "How does a field look at rest?",
          why:
            "Inputs are where a learner commits data (sign-in, settings) or code (the editor is separate). " +
            "The resting style decides how obvious it is that a thing can be typed into.",
          current: "daisyUI bordered input on surface-2, 2 px radius.",
          kind: "input",
          mode: "single",
          options: [
            { id: "outline", name: "Outlined box", desc: "A 1 px border around the field.", theory: "The clearest affordance and the most familiar; a page of outlined fields looks like a form, which is usually true.", demo: { style: "outline" } },
            { id: "underline", name: "Underline", desc: "A single rule, no box.", theory: "Quiet and editorial, excellent in a dense settings list; the hit area is ambiguous and focus is easy to miss.", demo: { style: "underline" } },
            { id: "filled", name: "Filled", desc: "A tinted field with no border.", theory: "Reads as a well and separates input from output (Gestalt); the fill must pass 3:1 against the page or it disappears.", demo: { style: "filled" } },
            { id: "floating", name: "Floating label", desc: "Label inside, moves up on focus.", theory: "Saves a line per field and keeps context while typing; the label is small at rest, and Thai labels can clip when they move.", demo: { style: "floating" } },
            { id: "inline", name: "Inline label", desc: "Label to the left, aligned.", theory: "Best for scanning a long settings form and for translation length differences; on mobile the label column squeezes the field.", demo: { style: "inline" } },
            { id: "prompt-rule", name: "Prompt line, rule under", desc: "A `›` caret, no box, a rule under the field.", theory: "Strongly in-character and unmistakably an input to a technical audience; a rule gives the field a visible floor so focus has somewhere to land, while autofill styling and the label position still need care.", demo: { style: "prompt-rule" } },
            { id: "prompt-box", name: "Prompt line, boxed", desc: "A `›` caret inside a field with a visible border.", theory: "Keeps the terminal cue and restores the visible bounds a field needs to be recognised; the box is the same one every other field uses, so the caret is the only terminal signal left.", demo: { style: "prompt-box" } },
            { id: "prompt-labelled", name: "Prompt line, labelled", desc: "A `›` caret with the label in its own column above.", theory: "The only prompt variant that keeps the name of the field visible while the caret carries the idiom, which is what a learner needs on a first visit; it costs a line per field.", demo: { style: "prompt-labelled" } },
            { id: "prompt-placeholder-chevron", name: "Prompt line, `›` marker", desc: "A `›` caret, and the name as the resting text that clears on typing.", theory: "No line spent on a label and the idiom still lands; the name disappears the moment typing starts, which is the documented cost of a placeholder name, and a screen reader announces the caret glyph unless it is marked decorative.", demo: { style: "prompt-placeholder-chevron" } },
            { id: "prompt-placeholder-shell", name: "Prompt line, shell marker", desc: "A `$` marker with the name as the resting text.", theory: "The oldest prompt in computing, so it borrows decades of familiarity; `$` also means price on this page, where a task costs credits, and that collision is the whole cost.", demo: { style: "prompt-placeholder-shell" } },
            { id: "prompt-placeholder-heavy", name: "Prompt line, heavy marker", desc: "A `❯` marker with the name as the resting text.", theory: "Same arrow, more mass, so the prompt reads at a glance beside body text; it dominates a 13 px line the way a bold first word does.", demo: { style: "prompt-placeholder-heavy" } },
            { id: "prompt-placeholder-solid", name: "Prompt line, solid marker", desc: "A `▸` marker with the name as the resting text.", theory: "A filled triangle reads as a play control before it reads as a prompt, which is a useful cue on a run button and a false one on a search field.", demo: { style: "prompt-placeholder-solid" } },
            { id: "prompt-placeholder-double", name: "Prompt line, double marker", desc: "A `❯ ❯` marker with the name as the resting text.", theory: "A double chevron lets a deep prompt and a shallow one read differently, which suits a terminal; on a single search field the second glyph is width spent on decoration.", demo: { style: "prompt-placeholder-double" } },
            { id: "segmented", name: "Stepped / segmented input", desc: "Fixed choices as a track, free text as a field.", theory: "Turns a difficult typed value into a recognition task, which is a real win for difficulty and stage; it is not a general text input and should not be the only style.", demo: { style: "segmented" } },
          ],
        },
        {
          id: "topic-chooser",
          title: "The topic chooser",
          scope: "learner",
          question: "How does the topic filter find, hold and list a topic?",
          why:
            "The tasks page filters by thirty-three topics and the column is narrow. Typing to filter a checkbox list is how a learner finds a topic they cannot name from memory, and how several topics are held at once without a second control.",
          current: "The topic column is a fixed checkbox list of five topics; there is no search, no suggestion, and no token.",
          kind: "chooser",
          mode: "single",
          options: [
            { id: "tokens-above-filtered-list", name: "Tokens above a filtered checkbox list", desc: "Chosen topics in a bar; the caret after them filters the checkbox list under it.", theory: "One list serves both finding and choosing: typing narrows it, a click holds the topic, and the held topics rise into the bar as tokens with an x. An empty caret means no filter, so the list is never empty by accident; the list is the same batch of rows the bank already draws, so there is one row component rather than two.", demo: { style: "tokens-above-filtered-list" } },
          ],
        },
        {
          id: "selection",
          title: "Selection controls",
          scope: "both",
          question: "How does a learner choose among options?",
          why:
            "Choice controls are where accessibility is most often lost: a custom switch that is not a " +
            "checkbox is invisible to assistive technology unless it is built correctly.",
          current: "The shipped selection controls are daisyUI checkboxes and radios at their defaults; nothing states how a chosen row should look.",
          kind: "selection",
          mode: "single",
          options: [
            { id: "native", name: "Native controls", desc: "Browser checkbox and radio, styled minimally.", theory: "The most accessible option by default and zero maintenance; looks different on every OS, which breaks a carefully designed page.", demo: { type: "native" } },
            { id: "custom", name: "Custom checkbox/radio", desc: "Styled with a real input underneath.", theory: "Consistent across platforms while keeping the semantics; needs careful focus and forced-colours testing.", demo: { type: "custom" } },
            { id: "switch", name: "Switch", desc: "An on/off toggle.", theory: "Perfect for a setting that applies immediately; wrong for a choice confirmed by a Save button, because it implies instant effect.", demo: { type: "switch" } },
            { id: "radio-cards", name: "Radio cards", desc: "Each choice is a full card.", theory: "Large targets and room for a description (Fitts + recognition); takes a lot of vertical space for more than four options.", demo: { type: "radio-cards" } },
            { id: "segmented", name: "Segmented control", desc: "Mutually exclusive options in one track.", theory: "Shows all choices and the current one at once; beyond four options the segments get too narrow to read, and it is easily mistaken for tabs.", demo: { type: "segmented" } },
            { id: "chips", name: "Chips", desc: "Multi-select tokens that wrap.", theory: "Best for many short options (topics, tags) and shows selection without a dropdown; chips are frequently mistaken for navigation, and removing one needs a clear control.", demo: { type: "chips" } },
          ],
        },
        {
          id: "table",
          title: "Table treatment",
          scope: "both",
          question: "How are rows of data separated?",
          why:
            "A verdict table and a progress table are read by scanning down a column. Row treatment decides " +
            "whether the eye stays on one row or slips into the next.",
          current: "The bank is rendered as rows in a list, not a table, and only the editor area scrolls horizontally.",
          kind: "table",
          mode: "single",
          options: [
            { id: "hairline", name: "Hairline rules", desc: "One 1 px line per row.", theory: "Accurate and quiet, and it scales to many rows; rules compete with the cells' own borders in a dense grid.", demo: { type: "hairline" } },
            { id: "zebra", name: "Zebra striping", desc: "Alternating row tint.", theory: "Keeps the eye on a long row with many columns; the tint reduces text contrast and reads as a spreadsheet.", demo: { type: "zebra" } },
            { id: "card-rows", name: "Card rows", desc: "Each row is a rounded card.", theory: "Touch-friendly and clearly one record; wastes vertical space and breaks column alignment between rows.", demo: { type: "card" } },
            { id: "sticky", name: "Hairlines + sticky header", desc: "Header stays while the body scrolls.", theory: "Solves the memory problem in long tables (recognition over recall); the sticky header needs a solid background or content shows through.", demo: { type: "sticky" } },
            { id: "borderless", name: "Borderless, spacing only", desc: "No rules; columns separated by space.", theory: "The calmest, most editorial table; at more than four columns the eye has no guide and rows blur.", demo: { type: "borderless" } },
            { id: "matrix", name: "Matrix / heatmap", desc: "Cells coloured by value.", theory: "Reveals patterns across topics and difficulties that a list hides; colour becomes the data, so it needs a legend and a colour-blind-safe ramp.", demo: { type: "matrix" } },
          ],
        },
        {
          id: "difficulty",
          title: "Difficulty display",
          scope: "learner",
          question: "How does a task show its difficulty?",
          why:
            "Difficulty is one integer, but it is also the learner's main filter and flow signal. The " +
            "display decides whether it reads as a rating, a curriculum stage, or a warning.",
          current: "The number in the task header and the band on the stage card; a level meter in the nav.",
          kind: "badge",
          mode: "single",
          options: [
            { id: "number-dots-band", name: "Number in the data, squares in the table", desc: "The stored value stays the integer; the table draws it as filled squares for its band.", theory: "Keeps one number as the source of truth for rating and sorting, and gives the table a shape a reader can compare down a column without reading digits; the squares are a rendering of the same number, so no second field, no band word to translate, and nothing new for the API to carry.", demo: { type: "number-dots-band" } },
            { id: "number", name: "Bare number", desc: "`1200`.", theory: "Precise, comparable and honest; meaningless without the Codeforces scale, which a TOI-Zero learner does not have (recognition over recall).", demo: { type: "number" } },
            { id: "number-rung", name: "Number + rung name", desc: "`1200 · TOI-Zero`.", theory: "The number for comparison and the name for orientation, with no new stored concept (the rung is computed). Two pieces of metadata in one badge.", demo: { type: "number-rung" } },
            { id: "rung", name: "Rung name only", desc: "`TOI-Zero`.", theory: "The most meaningful label for a beginner and impossible to compare finely; hides the 900 vs 1400 difference inside a stage.", demo: { type: "rung" } },
            { id: "dots", name: "Dots / pips", desc: "Four filled pips.", theory: "Instant relative sense of difficulty; abandons precision and adds a second visual language beside the number.", demo: { type: "dots" } },
            { id: "bar", name: "Continuous bar", desc: "A position on the 800–3500 range.", theory: "Shows distance and makes the ladder tangible (goal gradient); a bar without a labelled scale is a guess, and four rungs are not a continuum.", demo: { type: "bar" } },
            { id: "word", name: "Word only", desc: "Easy / Medium / Hard.", theory: "Most accessible to non-competitors and loses the one thing competitive programmers compare; three words cannot express 28 bands.", demo: { type: "word" } },
            { id: "number-colour", name: "Number + colour ramp", desc: "The number tinted by band.", theory: "Pre-attentive comparison down a list; colour alone would fail 1.4.1, and a seven-hue ramp is not a readable scale.", demo: { type: "number-colour" } },
          ],
        },
        {
          id: "empty",
          title: "Empty state",
          scope: "both",
          question: "What does a list show when nothing matches?",
          why:
            "An empty state is the one screen with no content to carry it, so it is where voice and " +
            "navigation either help or abandon the learner. The repo's invariant forbids a placeholder " +
            "that looks like real material.",
          current: "A plain sentence: nothing matches, or nothing here yet.",
          kind: "state",
          mode: "single",
          options: [
            { id: "sentence", name: "Plain sentence", desc: "What happened, and the state.", theory: "The current rule: honest, translatable, no false material. Gives no way out, which leaves the learner stuck in an empty page.", demo: { type: "empty-sentence" } },
            { id: "sentence-cta", name: "Sentence + one action", desc: "Explains and offers the next step.", theory: "Turna a dead end into a route (error recovery); the action must be genuinely useful or it becomes a nag.", demo: { type: "empty-cta" } },
            { id: "suggestion", name: "Nearest alternative", desc: "Shows the closest task that does match.", theory: "Keeps information scent alive and uses the bank's own selection rule; implies the filter was wrong, which may be the user's intent to browse a narrow slice.", demo: { type: "empty-suggest" } },
            { id: "icon", name: "Icon + sentence", desc: "A small glyph lifts the block.", theory: "Slightly warmer and helps scanning; icons for \"nothing\" are the hardest to draw meaningfully.", demo: { type: "empty-icon" } },
            { id: "illustration", name: "Illustration + sentence", desc: "A drawn scene.", theory: "Best at lowering anxiety for beginners; heavy, hard to keep in one style, and the wrong tone for an empty filter result.", demo: { type: "empty-illustration" } },
          ],
        },
        {
          id: "loading",
          title: "Loading and waiting",
          scope: "both",
          question: "What shows while the server answers?",
          why:
            "Most cms-learn pages are a server round trip, and a judge verdict can take seconds. Feedback " +
            "under the Doherty threshold feels instant; past it, the shape of the feedback changes the perceived wait.",
          current: "Nothing on the shipped pages states that work is in progress beyond htmx swapping content in place.",
          kind: "state",
          mode: "single",
          options: [
            { id: "instant", name: "Nothing (fast enough)", desc: "No loading affordance; the page swaps.", theory: "Cleanest when the round trip is genuinely under ~200 ms; on a slow link it looks like a dead button and invites double submission.", demo: { type: "loading-none" } },
            { id: "spinner", name: "Spinner", desc: "A rotating indicator.", theory: "Universally understood and cheap; communicates only that something happens, and does not reserve space, so the page jumps.", demo: { type: "loading-spinner" } },
            { id: "skeleton", name: "Skeleton", desc: "Grey blocks in the final layout.", theory: "Shortens perceived wait by promising the layout (and prevents layout shift); a skeleton that does not resemble the result feels like a lie.", demo: { type: "loading-skeleton" } },
            { id: "bar", name: "Determinate progress", desc: "A bar that fills.", theory: "Honest for a judge run with known test count and reduces abandonment; most web requests cannot report honest progress, so it would be a fiction.", demo: { type: "loading-bar" } },
            { id: "text", name: "Inline status text", desc: "\"Judging…\" next to the button.", theory: "Precise and accessible, and it keeps the button's position stable; too quiet for a wait longer than a second.", demo: { type: "loading-text" } },
            { id: "optimistic", name: "Optimistic UI", desc: "Show success before the server confirms.", theory: "Feels instant and is the wrong tool for an irreversible judge verdict: a false \"accepted\" is worse than any wait.", demo: { type: "loading-optimistic" } },
          ],
        },
        {
          id: "error",
          title: "Error presentation",
          scope: "both",
          question: "Where does an error appear?",
          why:
            "Errors are the highest-stakes copy in the product: a wrong answer, a compile failure, a rejected " +
            "sign-in. Placement decides whether the learner can act on it without hunting.",
          current: "Inline text under the field for forms; the verdict takes over the result area.",
          kind: "state",
          mode: "single",
          options: [
            { id: "inline", name: "Inline, beside the cause", desc: "Next to the field or the failing test.", theory: "Satisfies proximity (Gestalt) and error recovery; an error at the bottom of a long form is invisible if the field is off-screen.", demo: { type: "error-inline" } },
            { id: "summary", name: "Summary at the top", desc: "A list of everything wrong.", theory: "The accessible pattern for long forms, and it pairs with a focus jump; it separates the message from the cause, so each item must link back.", demo: { type: "error-summary" } },
            { id: "inline-summary", name: "Summary + inline", desc: "Both, linked.", theory: "Best recovery for multi-field forms and the recommended pairing in accessibility guidance; the most markup and the most places to keep in sync.", demo: { type: "error-both" } },
            { id: "banner", name: "Page banner", desc: "A strip across the top.", theory: "Impossible to miss and survives scrolling; it looks like a system notice, which triggers banner blindness.", demo: { type: "error-banner" } },
            { id: "toast", name: "Toast", desc: "A floating message that disappears.", theory: "Non-blocking and good for background success; it disappears, so it fails WCAG timing for errors and is missed entirely by screen-reader users unless announced.", demo: { type: "error-toast" } },
            { id: "modal", name: "Modal dialog", desc: "Blocks until acknowledged.", theory: "Forces attention and is the heaviest possible interruption; for a compile error it halts the work the learner was about to do.", demo: { type: "error-modal" } },
            { id: "page", name: "Full error page", desc: "A dedicated screen.", theory: "Honest for a server failure with nothing to return to; it throws away the context the learner had.", demo: { type: "error-page" } },
            { id: "page-playful", name: "Full page, playful", desc: "The whole screen with the code drawn large and its segments in different colours.", theory: "A failed request is a moment the product can own rather than apologise for; a segmented enormous code reads as a poster and lowers the sting of a dead end, and it risks looking unserious to a learner whose submission was just lost.", demo: { type: "error-page-playful" } },
            { id: "page-tui", name: "Full page, a terminal", desc: "The screen is a terminal: the failure printed, the next commands as rows.", theory: "The product's own language, taken seriously: rows that take a click and a key, and a prompt that is the same field as the topic filter.", demo: { type: "mock-terminal" } },
            { id: "page-orbit", name: "Full page, a lost page drifting", desc: "The screen tilts and a small card drifts, as if the page fell off.", theory: "The page describes its own state instead of saying it: a card off its grid reads as 'the thing you wanted is not here'; it is illustrative and needs a still frame for reduced motion.", demo: { type: "error-page-orbit" } },
            { id: "page-console", name: "Full page, a terminal that admits it", desc: "A mock terminal prints the failure line by line, then offers Retry as the next command.", theory: "Speaks the product's own language and makes Retry feel like typing the next command; the joke wears thin at the third reload, and a learner may read the mock output as real judge output.", demo: { type: "error-page-console" } },
            { id: "page-sticker", name: "Full page, sticker and hand note", desc: "A torn sticker with the code, and a short note in a marginal hand.", theory: "The most personal of the five, so the page feels written rather than generated; a drawn hand clashes with a text-first product and the note's tone must be written, not improvised.", demo: { type: "error-page-sticker" } },
            { id: "page-glitch", name: "Full page, the page comes apart", desc: "The title and the panels split and settle out of line, then a code sits in the gap.", theory: "Says 'broken' without a sentence; a page that looks broken on purpose is the hardest to tell from one that is broken, and it is the heaviest under reduced motion.", demo: { type: "error-page-glitch" } },
            { id: "page-void", name: "Full page, the empty grid", desc: "Where the rows should be, the grid stays drawn and nothing fills it.", theory: "The absence of content is the illustration, which costs nothing and is honest; it is quiet to the point that a distracted learner may read it as still loading.", demo: { type: "error-page-void" } },
          ],
        },
        {
          id: "error-page-layout",
          title: "The shapes of a playful error page",
          scope: "both",
          question: "Which of the five playful error pages should the product own?",
          why:
            "An error page is the one screen that has nothing to show, so its shape is entirely a design choice. Five directions are drawn in full; the record keeps one, or none.",
          current: "A plain centred code with a sentence and a Retry button.",
          kind: "state",
          mode: "single",
          options: [
            { id: "segmented-code", name: "A giant segmented code", desc: "The code at poster size, one colour per digit.", theory: "Typography does the work: no illustration, no motion, and the size carries the emotion; an oversized number still says 'number', not 'this page is missing'.", demo: { type: "error-page-playful" } },
            { id: "drifting-card", name: "A card off its grid", desc: "The page tilts and a small card drifts away from it.", theory: "The illustration is a fact about the page; it needs a still frame under reduced motion and a drawn card that must not read as real content.", demo: { type: "error-page-orbit" } },
            { id: "page-tui", name: "A terminal that admits it", desc: "The failure printed line by line, Retry as the next command.", theory: "The most in-voice of the five; a mock output must never be mistakable for a real judge line.", demo: { type: "error-page-console" } },
            { id: "sticker-note", name: "Sticker and hand note", desc: "A torn sticker with the code and a note written beside it.", theory: "The most human; the drawn hand fights an editorial product whose whole identity is type.", demo: { type: "error-page-sticker" } },
            { id: "coming-apart", name: "The page comes apart", desc: "Panels split and settle out of line.", theory: "The strongest feeling of a failure; a deliberately broken screen is hard to tell from a real one, and it is the heaviest under reduced motion.", demo: { type: "error-page-glitch" } },
            { id: "empty-grid", name: "The grid with nothing in it", desc: "The row grid stays drawn and empty.", theory: "Costs nothing, honest, and quiet; it can be read as still loading.", demo: { type: "error-page-void" } },
            { id: "none-plain", name: "None of them, keep it plain", desc: "The code, the sentence, the button.", theory: "An error page is read once and left; personality on it is spent on a moment nobody wants to linger in.", demo: { type: "error-page" } },
          ],
        },
      ],
    },
    {
      id: "taskpage",
      title: "7 · The task page",
      intro:
        "This is the screen the product exists for: read a statement, write code, submit, read a verdict. " +
        "Every choice here is a trade between reading conditions and writing conditions, and the phone " +
        "version is a genuinely different layout rather than a narrower one.",
      dimensions: [
        {
          id: "statement-layout",
          title: "Statement and editor arrangement",
          scope: "learner",
          question: "How do the statement and the code editor share the screen?",
          why:
            "Reading a statement and writing a solution are two tasks that constantly interrupt each other. " +
            "The arrangement decides how much of that interruption is scrolling versus split attention.",
          current: "Statement first, then the editor below it in the same column; verdicts replace a region below.",
          kind: "wire",
          mode: "single",
          options: [
            { id: "stacked", name: "Stacked single column", desc: "Statement, samples, editor, verdict in one scroll.", theory: "One reading order and a perfect phone layout; switching between the statement and the code means scrolling, which is a real interruption loop.", demo: { type: "stacked" } },
            { id: "two-col", name: "Two columns", desc: "Statement left, editor right.", theory: "Removes scrolling from the core loop (Mayer's split-attention work favours integrated sources); each column is narrow at laptop widths, so prose measure and code lines both suffer.", demo: { type: "two-col" } },
            { id: "resizable-collapsible", name: "Resizable, collapsible split", desc: "One divider per width at which the panes sit side by side; drag it, collapse either pane, and the split is remembered.", theory: "One arrangement answers every screen: above the wide breakpoint the panes sit side by side with a divider the learner drags, collapses or expands, and the remembered preference holds the trade they set; on a narrow screen the same two panes stack in one column with the same collapse controls, so a phone is not a second design. It costs one drag target and one stored preference, and a collapsed pane has to stay reachable by keyboard.", demo: { type: "resizable-collapsible" } },
            { id: "tabs", name: "Tabs", desc: "Statement and editor are alternate views.", theory: "Each pane gets full width, which is excellent for long code; only one thing is visible at a time, so the learner holds the statement in memory while coding.", demo: { type: "tabs" } },
            { id: "outline", name: "Document + sticky outline", desc: "One column, with a section outline that stays.", theory: "Best for long statements with six fixed sections (recognition over recall); it does nothing for the code-switching problem.", demo: { type: "outline" } },
            { id: "accordion", name: "Accordion sections", desc: "Only the section being read is open.", theory: "Keeps the page short and the editor nearby; hides the statement's structure and forces a click before reading, which slows a first read.", demo: { type: "accordion" } },
          ],
        },
        {
          id: "statement-mode",
          title: "Statement typography and tone",
          scope: "learner",
          question: "What should reading a statement feel like?",
          why:
            "The statement is the longest prose in the product and the only place a learner reads carefully. " +
            "Its typographic mode also tells them whether this is a book, a specification or a conversation.",
          current: "Plain paragraphs at 14 px with 1.7 leading, section headings, samples in boxes.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "mixed", name: "Mixed, one voice per section", desc: "The statement as an article, Input and Output and Constraints as a specification sheet, Samples as a transcript.", theory: "Each section reads in the form its content asks for: prose left to run as prose, the bounds scanned as label-and-value rows, the examples in the monospace a learner will paste them into. One page then carries three voices, so the change between them has to be deliberate — a rule and a heading per block, not a change of surface.", demo: { type: "mixed" } },
            { id: "book", name: "Book chapter", desc: "Serif or generous sans, wide margins, drop-cap optional.", theory: "Best long-form reading and a calm authority; mismatched with the terse rest of the product and with a 14 px mono chrome." },
            { id: "spec", name: "Specification sheet", desc: "Numbered sections, labelled fields, tight rules.", theory: "Matches how competitive programmers already read problems (limits, input, output) and makes constraints findable; it can read as cold, and a spec layout resists narrative explanation." },
            { id: "terminal", name: "Terminal transcript", desc: "Mono, prompt markers, no ornament.", theory: "Perfectly in-character and extremely literal; long prose in mono is slower to read, which is the opposite of what a statement needs." },
            { id: "wiki", name: "Wiki article", desc: "Dense links, inline code, info boxes.", theory: "Familiar and information-rich; the visual noise of boxes and links competes with the actual problem." },
            { id: "conversation", name: "Conversational", desc: "Second person, short paragraphs, examples in prose.", theory: "Lowest anxiety for a beginner and easy to follow; informal register can undercut a graded task and is harder to keep consistent across 33 topics." },
          ],
        },
        {
          id: "editor",
          title: "The code editor",
          scope: "learner",
          question: "What does the writing surface look like?",
          why:
            "The editor is the one island of client state the architecture allows, so this choice also decides " +
            "what happens without JavaScript. It is the most-used control in the product.",
          current: "CodeMirror 6, C++ highlighting, line numbers, active-line highlight, dark token theme, 21 rem min height.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "follow-page", name: "Follow the page", desc: "The editor takes the page's own ground, ink and accent, whichever theme the page is in.", theory: "One editor, one set of colours: the page's theme tokens drive the code surface as they drive every other surface, so the editor cannot drift from the page it sits in and there is no second palette to keep in step. It gives up the idea that code wants its own colours, and a very dark ground stays hard for readers who need light.", demo: { type: "follow-page" } },
            { id: "minimal", name: "Minimal editor", desc: "No line numbers, no active line, plain mono.", theory: "Maximum calm and fewer distractions; line numbers are how compile errors are located, so this makes the verdict harder to act on." },
            { id: "textarea", name: "Plain textarea", desc: "No syntax highlighting.", theory: "The bulletproof fallback and the smallest surface; C++ without highlighting is materially harder to read, and it gives up the one justified island." },
            { id: "focus", name: "Full-screen focus mode", desc: "The editor can take the whole viewport.", theory: "Removes every distraction during a long implementation; the statement disappears exactly when it is needed, so it must be one keystroke away." },
            { id: "diff", name: "Editor with inline diff", desc: "Shows the last submission beside the current draft.", theory: "Excellent for iterating after a wrong answer; a diff view at phone width is unreadable and doubles the editor's complexity." },
          ],
        },
        {
          id: "submit-placement",
          title: "Where submit lives",
          scope: "learner",
          question: "Where is the submit action relative to the editor?",
          why:
            "Submit is irreversible in the learner's mind even when it is not, and it is the highest-consequence " +
            "target on the page. Placement trades reach (Fitts) against accidental submission.",
          current: "The Submit control sits at the top of the editor panel, at the far right of its toolbar, and stays there while the page scrolls.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "floating-shortcut", name: "Floating action, with Ctrl+Enter", desc: "One control at the corner of the editor that stays on screen, and the key that submits from anywhere in the pane.", theory: "The action is where the hand already is after scrolling code, and the shortcut makes it reachable without leaving the keyboard, so a fast learner never touches it and a new one always finds it. A floating circle covers a line of code underneath it, it must stay off the verdict and the samples, and the shortcut needs a visible hint or it is invisible to anyone who does not guess.", demo: { type: "floating-shortcut" } },
          ],
        },
        {
          id: "verdict",
          title: "The verdict",
          scope: "learner",
          question: "How are the tests inside a subtask laid out after a run?",
          why:
            "The subtasks are fixed by the statement and the judge, so the verdict never invents them; inside one subtask the run has a first failure and a numbered list, and the layout decides whether that failure is the thing the eye lands on.",
          current: "A pushed verdict with the state; per-test cost, first-failure diff and limits beside it are not built.",
          kind: "verdict",
          mode: "single",
          options: [
            { id: "first-failure-then-numbered", name: "The first failure, then the numbered list", desc: "The failing test first with what it expected and got, then every test in its ordinary number order.", theory: "The failing test is the only one a learner acts on, so it leads; the list behind it is ordinary and complete, which means no test has to be opened and nothing is hidden. It spends the top of the pane on one test, and on a hundred tests the list is a long scroll — which is why the list is read, not scanned.", demo: { type: "first-failure-then-numbered" } },
            { id: "numbered-expand-in-place", name: "The numbered list, opening in place", desc: "Every test in order; a row opens where it sits to show what it expected and got.", theory: "One order and nothing repeated: the list is the result, and the detail a learner needs arrives under the same row instead of in a second panel or a separate page. The failed row is the only one opened by default, because it is the only one the learner acts on. A row that opens must be a real button for the keyboard, must announce what it opened, and a long expected output must not push the rows below it off the screen.", demo: { type: "numbered-expand-in-place" } },
            { id: "first-failure-only", name: "The first failure only", desc: "Nothing but the failing test and what it expected.", theory: "The shortest path to the next edit; it hides whether the rest of the run passed, which is the first thing a learner wants to know.", demo: { type: "first-failure-only" } },
          ],
        },
        {
          id: "sample-note",
          title: "The note under a worked example",
          scope: "learner",
          question: "What may a note under a worked example say?",
          why:
            "A note that walks the example teaches the problem; a note that walks the solution gives it away. AtCoder writes one where the sample needs reading and leaves the rest bare, so the rule is about what the note may do, not whether notes exist.",
          current: "Statements have no note under their samples; the samples are two code blocks and a heading.",
          kind: "io",
          mode: "single",
          options: [
            { id: "trace-the-example", name: "Trace the example", desc: "The note follows the sample's own numbers to the answer, in the reader's vocabulary.", theory: "The AtCoder habit: 125 + 175 = 300, the second choice is 300, so print 2. It teaches how to read the input, never why the intended algorithm works, so it cannot be copied into a solution and it never narrows the search to one technique.", demo: { type: "note-trace" } },
            { id: "state-the-constraint", name: "State the case the example covers", desc: "One line saying which edge the sample shows, with no arithmetic.", theory: "The shortest note that still earns its place: 'this is the case with a single choice'. It tells the reader what to test against without doing any of the work for them.", demo: { type: "note-constraint" } },
            { id: "hint-the-direction", name: "Point at the direction of a solution", desc: "A line such as 'a breadth-first search over the grid edges suffices'.", theory: "Removes the part of the task the problem exists to test, so a learner copies the technique instead of finding it; it is the line between a worked example and an editorial.", demo: { type: "note-hint" } },
            { id: "none", name: "No note at all", desc: "The samples stand bare, as they do in most statements.", theory: "Nothing to get wrong and nothing to translate; a sample whose inputs are not self-explanatory then teaches nothing, which is the reason the first option exists.", demo: { type: "note-none" } },
          ],
        },
        {
          id: "sample-io",
          title: "Sample input / output",
          scope: "learner",
          question: "How are worked examples presented?",
          why:
            "Samples are the fastest way to understand a statement, and the first thing a learner copies. " +
            "Their layout decides whether a statement reads as a document or a form.",
          current: "Samples render as two plain code blocks under a heading, with no input/output pairing rule and no copy affordance.",
          kind: "io",
          mode: "single",
          options: [
            { id: "side", name: "Side by side", desc: "Input left, output right.", theory: "Makes the transformation visible in one fixation; on a phone each box becomes half-width and long lines wrap badly.", demo: { type: "side" } },
            { id: "stacked", name: "Stacked", desc: "Input above output.", theory: "Works at every width and reads in the order the program runs; it doubles the vertical space and separates the pair.", demo: { type: "stacked" } },
            { id: "tabs-side-by-side-note", name: "Tabbed examples, input beside output, note under", desc: "Examples as tabs; the open one shows input and output side by side, with a short explanation underneath.", theory: "The tab holds the count and the pair holds the comparison, and the note is where a first example stops being a puzzle. AtCoder writes a note under the samples it needs to explain and leaves the others bare, so the note is content, not furniture: the statement may carry none, and when it does it must explain the sample rather than the solution.", demo: { type: "tabs-side-by-side-note" } },
            { id: "copy", name: "Inline with copy buttons", desc: "Samples sit in the prose with a copy control.", theory: "Saves a step for the main use (paste into the editor) and keeps context; a copy button is a tiny target and needs a confirmation state.", demo: { type: "copy" } },
            { id: "collapsible", name: "Collapsible", desc: "Closed until opened.", theory: "Keeps a long statement short; hides the part a learner most needs, and an example nobody opens teaches nothing.", demo: { type: "collapsible" } },
          ],
        },
        {
          id: "limits",
          title: "Limits and resources",
          scope: "learner",
          question: "How are time and memory limits shown?",
          why:
            "Limits are decision inputs: they tell a learner whether an O(n log n) solution is required. " +
            "Hiding them saves space and costs correctness.",
          current: "One line in the task header: time and memory labels with values.",
          kind: "limits",
          mode: "single",
          options: [
            { id: "header", name: "Header line", desc: "`1 s · 256 MB` beside the title.", theory: "Always visible without competing with the statement, and it is compact; easy to skim past.", demo: { type: "header" } },
            { id: "badges", name: "Badge row", desc: "Each limit is a labelled badge.", theory: "Scannable and extensible (time, memory, output cap); badges multiply and start to look like topics.", demo: { type: "badges" } },
            { id: "table", name: "Limits table", desc: "A small two-column table.", theory: "Explicit and precise; it gives a minor fact the visual weight of content.", demo: { type: "table" } },
            { id: "tooltip", name: "On demand", desc: "An info control reveals the limits.", theory: "Keeps the page minimal; hides a decision input behind an interaction, which is the definition of a recognition failure.", demo: { type: "tooltip" } },
            { id: "inline", name: "Inline in constraints", desc: "Stated inside the constraints section.", theory: "Read where the reasoning happens and needs no separate component; it is invisible to a learner who jumps straight to the editor.", demo: { type: "inline" } },
          ],
        },
      ],
    },
    {
      id: "motion",
      title: "8 · Motion and feedback",
      intro:
        "Motion is the only design material that costs attention over time. Its job here is to explain " +
        "change — a verdict arriving, a panel opening — never to entertain. Note that the token layer " +
        "already disables all motion under prefers-reduced-motion, which every option below must keep.",
      dimensions: [
        {
          id: "motion-level",
          title: "Motion and the run",
          scope: "learner",
          question: "What does the verdict do while it runs, and when it lands?",
          why:
            "A run is not one event: every test goes from waiting to running to answered while the learner waits, and the result is meant to be felt. Motion is how that is said, and a fade onto a static status is the smallest possible way to say it.",
          current: "Nothing animates the run: the verdict is swapped in as static text, and the only motion is the htmx swap itself.",
          kind: "motion",
          mode: "single",
          options: [
            { id: "pulse-dots", name: "Pulse and dots", desc: "The focused test pulses while it runs, then a short wave settles the row as it is answered; the status lands with a single scale, used everywhere.", theory: "The quietest playful answer: one pulse says which test is live, one wave says the row is done, and one small scale says the row was replaced. It stays legible at a glance because the status is a word, and it costs nothing once the run is over. It has no moment that celebrates an accepted task, which is the part a beginner remembers.", demo: { type: "motion-pulse-dots" } },
            { id: "row-flip", name: "Rows flip", desc: "Each test row turns over to its status as it is answered, and the status lands with one small flip.", theory: "The flip is a physical answer to a physical act, and it carries the eye down the list as the run advances, so a long run reads as progress rather than as silence. A hundred flips at once is chaos, so the flip has to be staggered and capped, and a list that turns over cannot be read at the speed of a finished run.", demo: { type: "motion-row-flip" } },
            { id: "graph-draw", name: "The trail draws itself", desc: "The accepted tests draw a line that advances, a wrong answer stops it, and the status lands as the last segment.", theory: "The one shape that says early or late without a number: a failure at test 3 is visibly a short line. It is a second data language next to the row status, so it must never be the only place a state is stated, and on a phone the line has to fold rather than scroll.", demo: { type: "motion-graph-draw" } },
            { id: "celebration", name: "A win worth watching", desc: "Accepted at the end of the run brings a staggered card and a small burst; anything else lands with the same mark as a single test.", theory: "The product's emotional peak gets a peak: the card arrives in pieces and the burst marks the moment, and it is the only motion a learner will talk about. Celebration on every accepted submission wears out fast, and the same card on a wrong answer turns a mistake into a scolding, so it must fire once and only on a full pass.", demo: { type: "motion-celebration" } },
          ],
        },
        {
          id: "motion-duration",
          title: "How long one change takes",
          scope: "learner",
          question: "How long should a change take from start to finish?",
          why:
            "The curve and the length are two questions, so this one only asks how long. It is the number a reader feels as the pace of the whole product, and it is the same for the press, the pane and the card.",
          current: "Nothing states a duration; the htmx swap is as fast or as slow as the network.",
          kind: "motion",
          mode: "single",
          options: [
            { id: "ms-100", name: "100 ms", desc: "One quick gesture, over almost before it starts.", theory: "Under a tenth of a second a change reads as instant rather than as movement; it confirms the press and explains nothing else, so a pane that arrives at this speed reads as a jump.", demo: { type: "ms-100" } },
            { id: "ms-150", name: "150 ms", desc: "Fast enough to feel immediate, long enough to be seen.", theory: "The ordinary choice for interface feedback: the eye reads it as a deliberate change and the hand never waits. It is the least memorable of the five, which for a press is the point.", demo: { type: "ms-150" } },
            { id: "ms-250", name: "250 ms", desc: "A beat you notice, on every change.", theory: "A quarter second is where movement becomes expressive and where repetition becomes sticky: fine once, tiring on the fifth press.", demo: { type: "ms-250" } },
            { id: "ms-400", name: "400 ms", desc: "Slow and deliberate: a change you watch rather than a change you catch.", theory: "Long enough to be a moment and to carry character, and long enough to delay a verdict the learner is waiting for; it is only defensible where the moment is worth waiting for.", demo: { type: "ms-400" } },
          ],
        },
        {
          id: "motion-curve",
          title: "Which curve a change follows",
          scope: "learner",
          question: "What shape does a change take while it happens?",
          why:
            "The duration says how long a change takes; the curve says how it moves inside that time, and two changes of the same length feel entirely different. It is a separate question because it is a separate feeling.",
          current: "Nothing states a curve; whatever the browser does by default is what the product does.",
          kind: "motion",
          mode: "single",
          options: [
            { id: "linear", name: "Linear", desc: "Constant speed, the same at the first instant and the last.", theory: "Reads as mechanical for anything that moves, and is the only sensible curve for a fade or a bar filling at a steady rate.", demo: { type: "timing-linear" } },
            { id: "ease-out", name: "Ease-out", desc: "Fast at the start, soft at the end.", theory: "The ordinary curve for something arriving: it spends its time where the eye is already looking and lands without a bump.", demo: { type: "timing-out" } },
            { id: "ease-in-out", name: "Ease-in-out", desc: "Gentle at both ends, fastest in the middle.", theory: "Suits something that moves across the screen and needs to start without a jolt; on a short press it reads as hesitation.", demo: { type: "timing-inout" } },
            { id: "spring", name: "Spring", desc: "Overshoots its end and settles back.", theory: "The only curve with physical character: it can feel alive, and it can look wrong the moment the overshoot crosses a boundary it should not.", demo: { type: "timing-spring" } },
          ],
        },
        {
          id: "progress-anim",
          title: "Progress feedback",
          scope: "learner",
          question: "How does progress (done/total, current rung) animate?",
          why:
            "Progress is the main motivational signal in the product, and the goal-gradient effect says " +
            "a visible goal accelerates effort. Animation can amplify that or turn it into noise.",
          current: "Nothing animates progress: a count changes when htmx swaps it, and no bar or number transitions.",
          kind: "motion",
          mode: "single",
          options: [
            { id: "static", name: "Static fill", desc: "A bar that simply shows the value.", theory: "Honest and legible; it is also the calmest, so the goal is visible without demanding attention.", demo: { type: "progress-static" } },
            { id: "fill", name: "Animated fill on load", desc: "The bar grows once when the page opens.", theory: "Draws the eye to progress (goal gradient) at the cost of a small delay; an animated bar can read as still loading.", demo: { type: "progress-fill" } },
            { id: "count", name: "Count-up number", desc: "The number ticks up.", theory: "Satisfying at a milestone and pointless on every visit; it also delays the truthful value.", demo: { type: "progress-count" } },
            { id: "confetti", name: "Confetti on completion", desc: "Celebration when a stage closes.", theory: "A strong, rare positive peak; confetti for a stage that a learner did not find hard is patronising, and it is the least accessible option.", demo: { type: "progress-confetti" } },
            { id: "streak", name: "Streak flame", desc: "A daily streak indicator.", theory: "Powerful habit loop (loss aversion); it rewards showing up over understanding, and a broken streak is a punishment for being ill.", demo: { type: "progress-streak" } },
          ],
        },
        {
          id: "sound",
          title: "Sound and haptics",
          scope: "learner",
          question: "Does the interface make noise?",
          why:
            "Sound is the highest-arousal feedback channel and the only one a classroom of thirty cannot " +
            "ignore. It is also entirely optional on the web, so the cost is mostly cultural.",
          current: "The shipped product makes no sound at all, on success or on failure.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "none", name: "Silent", desc: "No audio or vibration.", theory: "The safe default in shared rooms and on school hardware; it also removes the fastest confirmation channel for a verdict arriving off-screen." },
            { id: "chime", name: "Soft chime on accepted", desc: "One short tone on success only.", theory: "A positive peak without interrupting work; it sounds in an exam room, which is exactly where it must not." },
            { id: "both", name: "Success and failure tones", desc: "Distinct tones per outcome.", theory: "Redundant feedback for a learner watching a long run; a failure tone in a classroom is a public announcement of a private mistake." },
            { id: "optin", name: "Opt-in sound with a toggle", desc: "Off by default, available in settings.", theory: "Keeps the default silent while serving the learner who wants the cue; one more preference to store and to localise." },
          ],
        },
      ],
    },
    {
      id: "access",
      title: "9 · Accessibility and language",
      intro:
        "The product is Thai-first, bilingual and used in classrooms with projectors, shared laptops and " +
        "mixed vision. These are not compliance items bolted on at the end; they change the layout.",
      dimensions: [
        {
          id: "lang-switch",
          title: "The language switch",
          scope: "both",
          question: "What does the control that changes locale look like, and where does it sit?",
          why:
            "Switching language changes the page's content, not its settings, so it has to be findable without opening a menu. English is the base and Thai is the first additional language, so nothing here may be designed for exactly two: the control lists the locales the data carries and has to survive a third and a fourth. This question is the control itself. How the address carries the locale is the next question.",
          current: "A text link in the header showing the other locale's name.",
          kind: "lang",
          mode: "single",
          options: [
            { id: "link", name: "Header text link", desc: "One name in the header: the language you would switch to.", theory: "Zero hidden state and one target, and it costs almost no header width. It only works with two locales, because a single label cannot say which of three you would land in; and the label does not say whether it names the current locale or the other one, which is the classic wrong-way click.", demo: { type: "link" } },
            { id: "select", name: "Header select", desc: "A dropdown listing every locale the data carries.", theory: "The only shape here that stays honest at any count: it states the current locale explicitly and adds a third or fourth without a layout change. It turns a one-click change into a two-step one, and a dropdown in chrome reads as a setting rather than as content.", demo: { type: "select" } },
            { id: "segmented", name: "Segmented, one cell per locale", desc: "Every locale visible as a cell, the current one marked.", theory: "Unambiguous in one click and it shows the other locales exist at all, which is recognition rather than recall; it spends header width in proportion to the count and stops working past three or four locales, and it looks like a filter beside the real nav. Sized by the longest locale name, not the shortest.", demo: { type: "segmented" } },
            { id: "footer", name: "Footer only", desc: "The control sits at the bottom of the page, out of the working header.", theory: "Keeps the header quiet and leaves the reading area to the content; a learner who lands on the wrong locale must scroll to the bottom of a long statement to fix it, which is a hard failure exactly when the page is unreadable.", demo: { type: "footer" } },
            { id: "inline", name: "Inline beside the statement", desc: "A link next to the statement heading, on the task page.", theory: "Sits where the wrong language hurts most and is impossible to miss while reading; it puts a control inside the content, implies each block has its own locale, and leaves the rest of the site without a switch.", demo: { type: "inline" } },
          ],
        },
        {
          id: "locale-address",
          title: "How the address carries the locale",
          scope: "both",
          question: "Where does the chosen locale live between pages, links and visits?",
          why:
            "The switch says which locale a reader wants; this says where that choice is kept. It decides whether a link, a bookmark, a reload and a first visit all land in the same language, and it is asked for a list of locales, not for two.",
          current: "A ?lang= query parameter on the address, read by choose_locale alongside Accept-Language.",
          kind: "lang",
          mode: "single",
          options: [
            { id: "query", name: "A query parameter", desc: "?lang=th on every address, as today.", theory: "The smallest change from what the product already does and already tests, and it survives a link or a bookmark; a parameter is dropped or ignored by caches, proxies and crawlers, and it makes two addresses for one page, so anything that counts or indexes pages counts both.", demo: { type: "addr-query" } },
            { id: "prefix", name: "A path prefix per locale", desc: "/th/tasks and /en/tasks, one address per page per language.", theory: "The honest and cacheable model: every page has one address in each language, so a link is shareable and a cache or crawler sees the language; it puts the locale into every route, every internal link and every form target, and a reader who does not watch addresses depends on the switch alone.", demo: { type: "addr-prefix" } },
            { id: "session", name: "Nowhere in the address", desc: "The locale is remembered per session and the address stays bare.", theory: "One address per page and nothing to rewrite in links; a shared link then lands in whatever language the reader's session holds, which is the one thing a link is for, and a cache cannot tell the languages apart at all.", demo: { type: "addr-session" } },
          ],
        },
        {
          id: "locale-first-visit",
          title: "What a first visit assumes",
          scope: "both",
          question: "Before anyone has chosen, which language does a page arrive in?",
          why:
            "Separate from where the choice is kept: this is what the product decides for a reader who has decided nothing. The code answers it today, so the current answer is one of the options and not a hidden default.",
          current: "The first Accept-Language tag decides, and anything that does not start with en gets Thai, so a visitor asking for German lands in Thai.",
          kind: "lang",
          mode: "single",
          options: [
            { id: "always-base", name: "Always the base language first", desc: "Every first visit arrives in English, whatever the browser asks for.", theory: "One predictable default, and English is the language every record is guaranteed to carry, so the first page can never fall back to a translation that does not exist. It ignores a signal the reader has already given, and it leaves every first-time Thai learner on a page they have to switch away from.", demo: { type: "first-base" } },
            { id: "accept-base", name: "Follow the browser, fall back to the base", desc: "The first acceptable tag picks among the supported locales; anything unsupported lands in English.", theory: "Respects the setting a reader already made, which is the strongest signal a first visit has, and it never lands anyone in a language they cannot read because anything unknown falls to the base. It trusts a header that is sometimes wrong, and a borrowed English laptop starts a Thai learner in English anyway.", demo: { type: "first-accept" } },
            { id: "thai-first", name: "Thai unless the request asks for English", desc: "What the product does today: a German, Japanese or Arabic visit all land in Thai.", theory: "Right for a school where nearly every reader is Thai, and cheap to write. Against a list of locales it is a defect rather than a default: an unsupported language falls to Thai, so the fallback is a translation rather than the base, and a visitor who cannot read Thai sees a page they cannot read at all.", demo: { type: "first-thai" } },
          ],
        },
        {
          id: "lang-display",
          title: "When a translation is missing",
          scope: "both",
          question: "What does a page show if one locale lacks a record?",
          why:
            "The schema allows one language to be absent. The rule here decides whether a student sees a " +
            "mixed-language page or an honest gap, and the repo forbids inventing fallback content.",
          current: "One-word fallback from the dictionary; a record may carry one locale only.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "fallback", name: "Fall back to the other locale", desc: "Show the available language, marked.", theory: "Nothing is hidden and the page is complete; mixed-language lines break reading flow and can look like a bug unless marked." },
            { id: "label", name: "Show a labelled gap", desc: "\"Not available in Thai yet.\"", theory: "Honest and invariant-compliant; a learner who needs Thai is left with nothing to read, which is worse than a marked fallback." },
            { id: "block", name: "Refuse to render the record", desc: "The task does not appear in that locale.", theory: "Keeps every locale internally consistent; silently shrinks the bank per locale and hides a data problem from the operator." },
            { id: "parallel", name: "Show both languages side by side", desc: "Thai and English blocks.", theory: "Useful for language learners and for teachers checking a translation; doubles the page and is tiring for a fluent reader." },
            { id: "perfield", name: "Per-field fallback with a marker", desc: "Title Thai, statement English, each marked.", theory: "Maximum availability with visible honesty; the most complex to render and the easiest to misread as a translation error." },
            { id: "locale-complete", name: "Publish only complete locales", desc: "Enforce both languages in the gate.", theory: "Guarantees a consistent experience and raises the authoring bar, which conflicts with the schema's explicit \"at least one language\" rule.", flag: "Reopens F-004 / the content schema (one locale allowed)" },
          ],
        },
        {
          id: "focus",
          title: "Focus indicator",
          scope: "both",
          question: "What does a keyboard-focused element look like?",
          why:
            "Focus is how a keyboard user knows where they are. It is a WCAG 2.2 requirement and the " +
            "single most common casualty of a custom design system (outline: none).",
          current: "Browser default outline; tokens do not define a focus ring.",
          kind: "focus",
          mode: "single",
          options: [
            { id: "default", name: "Browser default", desc: "Whatever the platform draws.", theory: "Correct by construction and impossible to break; it is often clipped by overflow and looks different on every browser.", demo: { type: "default" } },
            { id: "ring", name: "2 px accent ring", desc: "A visible ring offset from the element.", theory: "Unmissable on any ground and consistent everywhere; the accent must stay distinguishable from the element's own border.", demo: { type: "ring" } },
            { id: "double", name: "Double ring", desc: "Ink plus accent, two rings.", theory: "Works on both light and dark grounds without a second token set (the classic focus-visible recipe); visually heavy for small controls.", demo: { type: "double" } },
            { id: "underline", name: "Underline / background shift", desc: "A style change instead of an outline.", theory: "Quiet and fits an editorial surface; too subtle to spot, and it shifts layout if it adds a border.", demo: { type: "underline" } },
            { id: "hc", name: "High-contrast-only mode", desc: "Rely on forced-colours.", theory: "Serves the users who need it most; everyone else gets no visible focus, which fails 2.4.7 for the majority.", demo: { type: "hc" } },
          ],
        },
        {
          id: "text-size",
          title: "Text-size control",
          scope: "both",
          question: "Can a learner enlarge type in the product?",
          why:
            "WCAG requires 200% resize without loss. Browser zoom is the baseline; an in-product control is " +
            "a convenience that must not fight the browser's own zoom.",
          current: "Text size is fixed at the shipped 14 px body with four smaller and larger steps; there is no user control and no honouring of the browser's own preference.",
          kind: "textsize",
          mode: "single",
          options: [
            { id: "none", name: "Browser zoom only", desc: "No control in the product.", theory: "One less setting and the correct baseline if the layout is fluid (rem-based); the learner has to know the browser shortcut.", demo: { type: "none" } },
            { id: "three", name: "Three-step toggle", desc: "A− / A / A+.", theory: "Obvious and bounded, and easy to test; three steps is arbitrary and does not reach the learner who needs 150%.", demo: { type: "three" } },
            { id: "slider", name: "Slider", desc: "Continuous scale.", theory: "Precise and expressive; a slider is a poor target for a keyboard and a coarse control for one value.", demo: { type: "slider" } },
            { id: "account", name: "Saved in account settings", desc: "Set once, applies everywhere.", theory: "Persists across devices for a signed-in learner; does nothing for a signed-out visitor on a shared machine.", demo: { type: "account" } },
            { id: "compact", name: "Compact / comfortable text", desc: "Two presets, not a scale.", theory: "Easy to reason about with the type scale and easy to test; the labels describe density, not size, which confuses the intent.", demo: { type: "compact" } },
          ],
        },
        {
          id: "theme-toggle",
          title: "Where the theme choice lives",
          scope: "both",
          question: "If themes exist, where is the switch?",
          why:
            "A theme switch is a preference, not a task. Placement decides whether it is discoverable " +
            "without becoming a permanent distraction in the header.",
          current: "There is no toggle: the theme is set once in the document and the user cannot change it.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "header", name: "Header icon", desc: "A sun/moon button beside the language.", theory: "One click and discoverable; icon-only meaning is ambiguous and it competes with the primary action for attention." },
            { id: "settings", name: "Settings page only", desc: "Set once.", theory: "Keeps the header clean and gives the preference a proper home; a user who needs light now has to navigate away from the task." },
            { id: "menu", name: "Inside the profile menu", desc: "Grouped with language and account.", theory: "Logically grouped preferences (common region) and invisible until opened; the profile menu is itself already a second-level surface." },
            { id: "os", name: "No switch", desc: "Follows the OS only.", theory: "Zero interface cost and respects an existing setting; takes away a choice the user may want per-device." },
            { id: "cycling", name: "Three-state cycle", desc: "Auto → light → dark.", theory: "Keeps the OS option available after a manual override; a button whose next state is unknown is the thing users click most by accident." },
          ],
        },
        {
          id: "reduced-motion",
          title: "Reduced-motion and forced-colours policy",
          scope: "both",
          question: "How does the product respond to OS accessibility settings?",
          why:
            "These settings are the user telling the system what they need. Ignoring them is not a style " +
            "decision, and honouring them is cheap if the tokens are the only source.",
          current: "All motion is disabled under prefers-reduced-motion; forced-colours is not mentioned.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "always", name: "Always honour", desc: "Reduced motion and forced colours both.", theory: "Correct and invisible to everyone else. The current partial policy: motion is handled, forced-colours is not." },
            { id: "motion-only", name: "Motion only", desc: "Handle reduced motion, ignore forced colours.", theory: "Covers the most visible need; forced-colours users get a palette that may fail contrast in dark mode." },
            { id: "optin", name: "Opt-in accessibility mode", desc: "A switch the product exposes.", theory: "Discoverable inside the product; duplicates OS settings, and the people who need it usually do not go looking for it." },
            { id: "ignore", name: "Ignore both", desc: "Design assumes a default reader.", theory: "Simplest and inaccessible; also the option that most often ships by accident rather than by choice." },
          ],
        },
      ],
    },
    {
      id: "information",
      title: "10 · Information and content decisions",
      scope: "both",
      intro:
        "Layout decides where things are; this layer decides what exists at all. These are multi-select " +
        "on purpose: most screens carry several facts, and the question is which ones earn their space. " +
        "Every item still has to be traceable to stored data — nothing here invents a field.",
      dimensions: [
        {
          id: "task-card",
          title: "What a task card / row shows",
          scope: "learner",
          question: "Which facts appear on a task in the bank?",
          why:
            "A task row is the most repeated object in the product. Every field added to it is multiplied " +
            "by the size of the bank, and every field removed is a comparison the learner cannot make.",
          current: "Title, difficulty, topic badges, stage grouping and solved state.",
          kind: "fields",
          mode: "multi",
          options: [
            { id: "title", name: "Title", desc: "The only indispensable field.", theory: "Indispensable: without it a row identifies nothing. Costs one line of text at body size, and it is the only field a learner reads before deciding anything." },
            { id: "difficulty", name: "Difficulty number", desc: "Comparable across the bank.", theory: "The comparison a learner makes most: a number in the difficulty column lets two tasks be ranked without opening either, and the recorded tabular numerals keep that column straight." },
            { id: "rung", name: "Computed rung name", desc: "TOI-Zero … TOI–IOI, derived from the number.", theory: "Replaces the number with the ladder position, which says where the task sits in the path rather than how hard it is; a learner choosing freely reads the number, a learner following a track reads the rung." },
            { id: "topics", name: "Topic tags", desc: "What the task is about, from the controlled vocabulary.", theory: "Two or three tags answer 'do I know this?' before the click, which is the question that decides a browse; every tag is also content that has to be translated." },
            { id: "stage", name: "Stage / track link", desc: "Where it sits in the curriculum.", theory: "Grouping information repeated on every row; useful when the bank is listed without stage headings, noise when it is listed inside them." },
            { id: "solved", name: "Solved / attempted marker", desc: "Per-account state.", theory: "The only field that records history rather than the task, and the one that stops a learner re-solving what they already know; it needs a per-learner query on every row of the bank." },
            { id: "acceptance", name: "Acceptance rate", desc: "Share of submissions that pass.", theory: "A pass rate turns hard into hard for people like me and invites a learner to pick a winnable task; it is also a number that moves, so a row cached in a template goes stale.", flag: "Would need a new serving field; not in the current schema" },
            { id: "time", name: "Typical solve time", desc: "An estimate from real submissions.", theory: "Median solve time is the honest difficulty measure for a timed product, and it is expensive: it needs a percentile over every submission, not a column on the task.", flag: "Would need a new serving field and a defined estimator" },
            { id: "source", name: "Origin / contest", desc: "Where the problem came from.", theory: "Provenance tells a teacher where a task came from and tells a learner whether it is competition-grade; it never changes the decision a learner makes, which is why it belongs in the task, not the row." },
            { id: "author", name: "Author or setter", desc: "Attribution for generated tasks.", theory: "Human authorship is a claim the bank has to be able to defend; on a row it competes with difficulty for the same attention and answers a question nobody asked while browsing." },
            { id: "limits", name: "Time and memory limits", desc: "Useful only when comparing algorithms.", theory: "Time and memory limits are what make a task solvable-looking but not solvable; on the card they pre-attend to a constraint before the topic is known, and off it they are one click away." },
            { id: "example", name: "One-line statement preview", desc: "Invites reading without a click.", theory: "One sample pair on the row shows the shape of the input, which is worth more than any adjective; it also triples the height of the row, so a bank of hundreds shows a third as many." },
            { id: "hints", name: "Hint count / cost", desc: "What the token economy charges.", theory: "A hint count tells a learner what the task will give them before they commit, which is a promise rather than a fact; it belongs where the hint lives, not on the index." },
          ],
        },
        {
          id: "statement-sections",
          title: "Which statement sections exist",
          scope: "learner",
          question: "Which sections may a statement carry, and in what order?",
          why:
            "ADR 0031 fixes six sections and their order, and the generator writes them. This dimension " +
            "asks whether that set is complete for the reader — changing it is an ADR, not a template edit.",
          current: "Six fixed sections, generated from stored data: statement, input, output, constraints, examples, explanation. Order is enforced by the gate.",
          kind: "fields",
          mode: "multi",
          options: [
            { id: "statement", name: "Statement", desc: "The task itself.", theory: "The one section every task must have: without it there is nothing to solve. It carries the reading measure decision, so its width is not a style choice but the reason a statement is readable at all." },
            { id: "input", name: "Input", desc: "Format and bounds.", theory: "Separating input from the statement lets a learner re-read format while typing, which is the commonest re-read; it also doubles the length of a short statement, so it earns its place only where the format is not obvious." },
            { id: "output", name: "Output", desc: "Format and precision.", theory: "The output spec is where a wrong answer often begins, so it deserves its own heading; inline in the statement it is read once and misremembered." },
            { id: "constraints", name: "Constraints", desc: "What bounds a solution must respect.", theory: "Constraints are the difference between a brute force that passes and one that does not; a learner who reads them late has already chosen the wrong algorithm, so their position matters more than their wording." },
            { id: "examples", name: "Worked examples", desc: "The sample pairs, taken from the stored solution.", theory: "Worked examples are the only part of a statement a learner verifies against, and they belong beside the format they demonstrate; as a separate section they are found later and trusted less." },
            { id: "explanation", name: "Explanation", desc: "Why the sample answer is what it is.", theory: "An explained sample turns a demonstration into a teaching moment; it also gives away the first step, which is the difference between a hint and a spoiler." },
            { id: "subtasks", name: "Subtasks", desc: "Partial scoring by constraint.", theory: "Subtask scoring tells a learner which partial solution pays, so it changes what they attempt; it is also the one section that has to stay in step with the judge's real scoring.", flag: "The generator already models subtask constraints; no section renders them yet" },
            { id: "notes", name: "Notes / corner cases", desc: "Precision, negative zero, empty input.", theory: "Notes hold the exceptions the statement could not carry inline; each note is a rule a learner must not miss, so a long notes section is a sign the statement needs restructuring instead." },
            { id: "hints", name: "Paid hints", desc: "Sectioned hints bought with tokens (ADR 0011).", theory: "A hint section is progressive disclosure by design: it lets a stuck learner keep going without handing the solution to one who is not stuck, and it is the only section whose content is deliberately incomplete." },
            { id: "source", name: "Source and licence", desc: "Where the problem came from.", theory: "A source credits the setter and tells a teacher whether the task is competition-authentic; it changes no decision a learner makes, which is why it sits last." },
            { id: "editorial", name: "Editorial / solution", desc: "Revealed after solving.", theory: "An editorial after the task is solved is where the technique is named, which is the difference between solving one task and learning a pattern; before it is solved it is a spoiler." },
            { id: "tags", name: "Topic and difficulty block", desc: "Metadata beside the title, not inside the prose.", theory: "Tags are the vocabulary the bank is filtered by, so on the statement they confirm the learner's expectation rather than teaching anything new; they are also content that must be translated." },
          ],
        },
        {
          id: "verdict-fields",
          title: "What the verdict reports",
          scope: "learner",
          question: "Which facts accompany a verdict?",
          why:
            "A verdict that says only \"Wrong answer\" is a dead end; one that says everything is a log. " +
            "The useful middle is the information that changes the learner's next edit.",
          current: "Verdict state only; per-test cost, first-failure diff and limits beside the verdict are explicitly not built yet.",
          kind: "fields",
          mode: "multi",
          options: [
            { id: "state", name: "Verdict state", desc: "Accepted, wrong answer, TLE, MLE, compile error, runtime error.", theory: "One word answers the only question a learner asks first: submit again or not. Every other field is an explanation of that word, so this one cannot be dropped." },
            { id: "tests", name: "Tests passed / total", desc: "How far it got.", theory: "A count turns a verdict into a ratio, which is the difference between 'wrong' and 'nearly right'; it also tells a learner whether the failure is systematic or a single edge." },
            { id: "per-test", name: "Per-test cost", desc: "Time and memory for each test.", theory: "Per-test rows turn a verdict into a map of where it broke, which is what a learner debugs from; the cost is vertical space proportional to the number of tests." },
            { id: "first-fail", name: "First failing test", desc: "Its id and group.", theory: "The first failing test is the shortest path from a verdict to a next action, and it is cheap to compute; it hides whether the rest would also fail, which a count restores." },
            { id: "diff", name: "Expected vs actual diff", desc: "For the first wrong answer.", theory: "Expected against actual is the field that ends an argument: for output-format bugs nothing else is as direct, and for algorithmic bugs it is noise." },
            { id: "compiler", name: "Compiler output", desc: "Full diagnostics with line numbers.", theory: "The compiler message is evidence with a source position, so it needs no interpretation and cannot be improved by wording; it must be shown verbatim or not at all." },
            { id: "limits", name: "The limits that applied", desc: "So a TLE is interpretable.", theory: "Time and memory used against the limit separates 'slow' from 'wrong', which are different next actions; without it a timeout looks like a bug in the program." },
            { id: "subtask", name: "Subtask scores", desc: "Partial credit breakdown.", theory: "Subtask results are the only field that tells a learner what their partial solution earned, which is the score they see; it needs the judge to score the way the statement promised.", flag: "Depends on subtask scoring, which is not shipped" },
            { id: "history", name: "Previous attempts", desc: "The learner's own trend on this task.", theory: "Attempt history is context, not a verdict: it stops a learner re-reading the same failure as new, and it is the field that makes a third attempt feel like progress rather than repetition." },
            { id: "explain", name: "One-sentence cause", desc: "Plain-language summary of the failure.", theory: "A plain sentence in the learner's terms is the field a first-year needs and a competitor ignores; it costs a sentence of generated text per verdict and risks being wrong about why." },
            { id: "queue", name: "Queue position / wait", desc: "For a busy judge.", theory: "Actually the queue position, not a verdict field at all: it answers 'is the judge alive' rather than 'what happened', which is why it belongs on the submit control instead." },
          ],
        },
        {
          id: "progress-metrics",
          title: "Progress metrics",
          scope: "learner",
          question: "What does the progress page count?",
          why:
            "A metric is a promise that the thing is worth optimising. The current page counts attempts " +
            "and solves per topic and explicitly refuses to invent thresholds — that restraint is the baseline.",
          current: "Per topic: attempts and solves, with untried shown as untried; no invented mastery threshold.",
          kind: "fields",
          mode: "multi",
          options: [
            { id: "attempts", name: "Attempts", desc: "How many submissions.", theory: "Submission count is effort made visible, which motivates a learner who is stuck and shames one who is not; it is also the cheapest metric to compute, being a count on rows that already exist." },
            { id: "solves", name: "Solves", desc: "Distinct tasks accepted.", theory: "Solved count is the only metric that answers 'how far have I come' in one number, and it is the one a learner will quote; it hides that ten easy solves teach less than one hard one." },
            { id: "per-topic", name: "Per-topic breakdown", desc: "The current shape.", theory: "Per-topic totals show a learner where their knowledge is thin, which is the difference between practising and guessing; it needs every task tagged, and the tag vocabulary is a recorded decision of its own." },
            { id: "per-stage", name: "Per-stage completion", desc: "Done/total against the curriculum.", theory: "Per-stage progress connects the number to the path the learner chose, so it answers 'what is next' rather than only 'what is done'; it is the metric the map already shows, which raises the question of whether it needs repeating." },
            { id: "accuracy", name: "First-try accuracy", desc: "Solved without a failed attempt.", theory: "Acceptance rate per attempt measures understanding rather than persistence; a learner with high attempts and low accuracy is guessing, and no other single number says that." },
            { id: "streak", name: "Streak", desc: "Consecutive active days.", theory: "A streak rewards returning, which is the behaviour a practice product most needs; it also punishes a missed day, and a broken streak is the one metric that can make a learner quit." },
            { id: "time", name: "Time spent", desc: "Session or per-task time.", theory: "Time on task separates 'knows it' from 'eventually got it', which is what a competition rewards; it is also intrusive, needing timestamps over every solve.", flag: "No session timing is stored today" },
            { id: "recent", name: "Recent activity", desc: "A short reverse-chronological list.", theory: "Recent attempts are the only metric that reflects the last session, so a learner returning after a break sees where they stopped; as a list it is long and as a count it is meaningless." },
            { id: "weakest", name: "Weakest topic", desc: "Where the most failures cluster.", theory: "Naming the weakest topic turns a dashboard into advice, which is the only metric that tells a learner what to do next; it must be careful never to name a topic with too few attempts to judge.", flag: "Needs a rule for \"weak\"; the repo currently refuses invented thresholds" },
            { id: "compare", name: "Class comparison", desc: "Where the learner sits in a cohort.", theory: "A cohort comparison adds social proof and pressure in one number; it is the metric most likely to demotivate the learner who is behind, and the one that needs a cohort to exist at all.", flag: "Not in the data model and a privacy decision of its own" },
          ],
        },
        {
          id: "gamification",
          title: "Motivational mechanics",
          scope: "learner",
          question: "Which reward or habit mechanics exist?",
          why:
            "These change behaviour, not just looks, so they are design decisions with ethical weight. " +
            "The token economy is already accepted; everything else is optional.",
          current: "Tokens (10 per create, 1 per hint, refilling), and the curriculum's rungs.",
          kind: "fields",
          mode: "multi",
          options: [
            { id: "none", name: "None beyond the curriculum", desc: "Difficulty banding and visible progress only.", theory: "No mechanic is a decision, not an absence: it says the work is the reward, which is true of a tool for people who already chose to practise, and false for anyone who needs a reason to return." },
            { id: "tokens", name: "Token economy", desc: "Existing: spend to create tasks and reveal hints.", theory: "Credits price the help a learner can ask for, which is the fairest mechanic here because it charges for value received; it also means a learner can run out exactly when they are stuck." },
            { id: "rungs", name: "Rung progression", desc: "The four syllabus bands as visible levels.", theory: "Rungs make progress a position rather than a total, which is what the tracks already are; they also duplicate the map, and a rung is meaningless without the path it belongs to." },
            { id: "badges", name: "Badges / achievements", desc: "Named milestones.", theory: "Badges mark what a learner did once, which is a memory rather than a goal; a badge for a single solve rewards showing up, and a badge for ten in a row rewards not stopping." },
            { id: "streak", name: "Daily streak", desc: "Consecutive days of activity.", theory: "A streak is the mechanic that changes behaviour most per line of code, positive on return and negative on a missed day; the recorded no-level invariant has no bearing on it, but the ethics do." },
            { id: "leaderboard", name: "Leaderboard", desc: "Ranked by solves.", theory: "A leaderboard is motivation for the top and demotivation for everyone else; it is also the mechanic that leaks which accounts exist, which a product with minors has to weigh." },
            { id: "xp", name: "XP / points", desc: "A second currency beside tokens.", theory: "Experience points turn every act into a number that only grows, which suits a long path; they also make a hard task and an easy one worth the same if both are one solve." },
            { id: "daily", name: "Daily challenge", desc: "One shared task per day.", theory: "A daily task gives a reason to open the product on a day with no plan, and it overrides the learner's own choice, which is why it must be optional rather than the front door." },
            { id: "unlock", name: "Unlockable topics", desc: "Content gated behind completion.", theory: "Locking a stage makes progress a gate rather than a measurement; it protects a learner from a stage they cannot yet pass and blocks the one who wants to try, and the curriculum model has no locking today." },
          ],
        },
        {
          id: "header-info",
          title: "What the header carries",
          scope: "both",
          question: "Which controls and facts live in the persistent header?",
          why:
            "The header is seen on every page, so its contents are paid for everywhere. The inventory this is chosen " +
            "from is: identity, curriculum link, task-bank link, progress link, task search, token balance, level meter, " +
            "language switch, theme switch, profile menu, admin link, announcement banner. The four sets below are the " +
            "coherent groups those items form, and the set is what is decided here — the items inside it are recorded " +
            "with it.",
          current: "Site name, curriculum, all tasks, sign-in, language link and a level meter.",
          kind: "header",
          mode: "single",
          options: [
            { id: "set-route", name: "Route icons, search, account", desc: "Tasks, Topics and Tracks as switches, a search that opens the command list, the account at right.", theory: "Every destination is one click from every page and nothing depends on a glyph, because icon and label travel together; the cost is that navigation returns to the header, which the logo decision rejected for repeating the URL — a different claim, but a reopening all the same.", flag: "Touches decision 6: navigation returns to the header, with a different reason" },
            { id: "set-lean", name: "Two links, search, account", desc: "Curriculum and Tasks as text links, the search, the account.", theory: "Fewer claims on the eye, and search already covers a learner who knows what they want; it still spends header space on navigation and covers less ground than the route switches.", flag: "Touches decision 6: these are the links that were rejected" },
            { id: "set-classic", name: "Three text links, language, account", desc: "Curriculum, Tasks and Progress, plus language and sign-in.", theory: "The familiar shape and what ships today, so nothing has to be rebuilt; it is exactly the pattern the logo decision rejected, because the links repeated what the URL already said.", flag: "Repeats decision 6's rejection" },
            { id: "set-links-search", name: "Three links plus search", desc: "Curriculum, Tasks and Progress as text links, with the search on the right and the account beside it.", theory: "The familiar map plus the fastest discovery path: a learner who knows the task finds it by name, and one who does not still sees the three doors. It spends the most header space of the sets, and it is the pattern the logo decision rejected, so it is a deliberate reopening.", flag: "Touches decision 6: three links are the navigation that was rejected, now with search beside them" },
            { id: "set-minimal", name: "Identity and account only", desc: "The wordmark and the account, nothing else.", theory: "One control, nothing to keep in step with the content model, and the least to translate; with no sidebar and no header links the map then has to live entirely on the home page, which makes that decision carry the whole navigation.", flag: "Pushes all navigation onto the home page decision" },
          ],
        },
        {
          id: "stage-card",
          title: "What a stage card shows",
          scope: "learner",
          question: "On the curriculum page, what does each stage tell the learner?",
          why:
            "A stage is the unit of the path. Its card is where a learner decides whether to enter, so it " +
            "has to answer \"what is this, how much is left, and what do I do next\" without a click.",
          current: "Title, band range, topic badges, done/total, and one next task or a finished/empty sentence.",
          kind: "fields",
          mode: "multi",
          options: [
            { id: "title", name: "Stage title", desc: "TH and EN from the vocabulary.", theory: "The stage's name is the only field that cannot be inferred from its position; without it the map is a ladder of numbers." },
            { id: "description", name: "One-line description", desc: "What the stage covers.", theory: "A sentence saying what the stage teaches turns a label into a choice, which is what a learner new to the path needs; it also costs a line of translated prose per stage." },
            { id: "band", name: "Difficulty band", desc: "The numeric range.", theory: "A difficulty band tells a learner whether the stage is aimed at them before they open it, which is the number they compare against their own level; two numbers are cheap and unambiguous." },
            { id: "tags", name: "Topic tags", desc: "What is taught here.", theory: "Topic tags on a stage summarise its contents from the bank's own vocabulary, so the map cannot drift from what it serves; it also repeats what the stage description already says." },
            { id: "count", name: "Done / total", desc: "How much is left.", theory: "Done against total is the only field that says how much is left, and it is the one a learner uses to decide whether to start; it needs the bank's serving query to be counted per stage." },
            { id: "next", name: "The next task", desc: "From the bank's own selection rule.", theory: "Naming the next task removes the choice a a stuck map forces, and it is the strongest pull on an unfamiliar screen; it also makes the map an instruction rather than an overview." },
            { id: "bar", name: "Progress bar", desc: "The same count, visualised.", theory: "A bar visualises the count, which is faster to read at a glance and useless to a screen reader unless the count is there in text; it is the same fact twice." },
            { id: "empty", name: "An honest empty state", desc: "For a stage the bank cannot serve yet.", theory: "An honest empty state for a stage the bank cannot serve yet is what stops a learner concluding the product is broken; it is also the only place a gap in the corpus is admitted." },
            { id: "unlock", name: "Lock state", desc: "Whether the stage is available.", theory: "Whether a stage is available is a fact the model has no locking for, so this field would be a promise the curriculum cannot keep; it is listed because a map without it invites the question.", flag: "No locking exists in the curriculum model" },
          ],
        },
      ],
    },
    {
      id: "output",
      title: "11 · Output and print",
      intro:
        "A dimension added because the operator asked for A4 on save and the catalogue had nothing to answer it. " +
        "It sits last because it depends on everything above it: a print rule can only say what leaves the screen " +
        "once the screen has been decided.",
      dimensions: [
        {
          id: "print",
          title: "Printed and saved output",
          scope: "both",
          question: "What does a task look like when it is printed or saved to PDF?",
          why:
            "The operator asked for A4 on save. The screen page is not A4: at the recorded 16 px base its working " +
            "column is 1024 px, which is 271 mm at 96 dpi against an A4 sheet's 210 mm. A print rule therefore has " +
            "to say what leaves the screen rather than reformatting it, and that means deciding what belongs on paper.",
          current: "No print stylesheet exists; the browser would print the dark interface as it stands.",
          kind: "print",
          mode: "single",
          options: [
            { id: "sheet", name: "A statement sheet", desc: "A4, 20 mm margins, black on white, statement and samples only.", theory: "One sheet that holds exactly what a teacher hands out: the statement and its samples, black on white at 20 mm, so it prints without a browser guessing; it drops the editor and the verdict, which are not paper content." },
            { id: "page", name: "The page as it looks", desc: "The whole task page paginated, chrome dropped.", theory: "Nothing to design and nothing to maintain: the page prints as it looks with the chrome removed; it also prints the editor and the verdict, which are noise on paper, and two panes do not paginate well." },
            { id: "none", name: "Print what you see", desc: "No print rules at all.", theory: "Zero rules and the browser's own defaults; the result is the recorded dark ground laid onto paper, which printers invert badly and no reader wants.", flag: "Breaks on paper: the recorded ground is dark and printers lay down ink for it" },
            { id: "route", name: "A dedicated print view", desc: "A separate route renders the sheet, linked from the statement.", theory: "The cleanest sheet, and a second route to build, link, protect and keep in step with the statement; a learner who prints from the statement itself gets nothing unless the route is discoverable.", flag: "Adds a route the record has not budgeted" },
          ],
        },
      ],
    },
    {
      id: "behaviour",
      title: "12 · Behaviour the record created",
      intro:
        "Two dimensions that exist because the operator's own answers needed them and the catalogue had no place to put them: " +
        "the width at which the split collapses, and the credits the tasks page already spends.",
      dimensions: [
        {
          id: "breakpoint",
          title: "When the split collapses",
          scope: "learner",
          question: "At what screen width does the split pane become a single mobile view, and how?",
          why:
            "The operator asked for the split to hold until 720 px and then become a mobile view, and no dimension covered it. " +
            "The measurement that decides it: in the split shell at 1024 px the statement pane is 624 px, so below a 720 px " +
            "window the two panes would each fall under 350 px and the statement would wrap every few words.",
          current: "No breakpoint exists; the shell is one layout at every width.",
          kind: "breakpoint",
          mode: "single",
          options: [
            { id: "720-tabs", name: "Collapse at 720 into tabs", desc: "Below 720 the panes become Statement and Editor tabs.", theory: "One control that keeps both surfaces reachable and matches what a phone can show; a tab hides one pane at a time, so reading and typing never happen side by side, which is the loop the split existed for.", demo: { at: 720 } },
            { id: "720-stack", name: "Collapse at 720 into a stack", desc: "Below 720 the editor sits under the statement.", theory: "Nothing is hidden and scrolling replaces switching; a long statement pushes the editor off the first screen, so a learner edits after a scroll rather than beside the text.", demo: { at: 720 } },
            { id: "900-stack", name: "Collapse at 900 into a stack", desc: "The same stack, starting wider.", theory: "The panes keep their measure on small laptops, at the cost of collapsing a 13-inch screen that could still show both, if narrowly.", demo: { at: 900 } },
            { id: "600-tabs", name: "Collapse at 600 into tabs", desc: "Hold the split much longer.", theory: "Keeps the side-by-side loop on tablets; between 600 and 720 each pane is under 300 px, which wraps a statement every two or three words.", demo: { at: 600 } },
            { id: "container", name: "Collapse on the pane's own width", desc: "A container query, not the window.", theory: "The shell decides per surface, so the same component behaves correctly inside a narrow rail as on a phone; it is a newer mechanism, harder to test, and the record has no other container queries.", demo: { at: 640 } },
          ],
        },
        {
          id: "credits",
          title: "The credit economy",
          scope: "learner",
          question: "What do the random and new task actions cost, and where do credits come from?",
          why:
            "The tasks page already shows a random task at −5 and a new task at −20 with a coin mark, which the operator described, and nothing in the catalogue recorded what those numbers mean. " +
            "An economy that only spends is a wall; one that only earns is decoration.",
          current: "No economy exists. The token balance appears in some shipped surfaces but no rule sets it.",
          kind: "economy",
          mode: "single",
          options: [
            { id: "earn-solve", name: "Credits come from solved tasks", desc: "Random −5, new −20, and each accepted task pays in.", theory: "The cost is paid by the work it saves, so a learner who solves keeps the freedom to skip; it also means a stuck learner runs dry exactly when they need the random button most.", demo: { random: 5, fresh: 20 } },
            { id: "earn-daily", name: "Credits come from daily activity", desc: "A daily allowance, plus a bonus for a streak.", theory: "Nobody is priced out of asking for help, and the rhythm rewards returning; the allowance is free currency, so the cost only orders requests rather than limiting them.", demo: { random: 5, fresh: 20 } },
            { id: "free-cooldown", name: "Free, with a cooldown", desc: "No credits; a wait between random tasks.", theory: "No economy to balance, test or translate, and no learner ever blocked by balance; a timer is a blunt limiter and does nothing to stop a burst of requests.", demo: { random: 0, fresh: 0 } },
            { id: "free-scoped", name: "Free, limited by scope", desc: "Random stays inside the chosen topics and difficulty band.", theory: "The filter already narrows the bank, so a random task needs no price; a learner who wants something outside their band has to widen the filter, which is a visible action rather than a cost.", demo: { random: 0, fresh: 0 } },
            { id: "priced-band", name: "Price rises with difficulty", desc: "Cheap in the band, dearer above it.", theory: "Charges for the value received: a task well above the current band costs more, which discourages farming hard tasks for rating; the price becomes a rule learners have to read before acting.", demo: { random: 5, fresh: 20 } },
          ],
        },
        {
          id: "code-family",
          title: "The code family the pairing created",
          scope: "learner",
          question: "Which monospace family sets the editor and code blocks?",
          why:
            "Decision 16 created three roles — display, text and code — and only two were ever filled: Trirong for titles, Inter and Prompt for prose. The code role has no family in the record, which means a build session cannot set a line of code without asking. " +
            "The numerals decision already spends Commit Mono for digits and measures it there; whether the same family sets the editor is this question, not an inference from that one.",
          current: "Arundina Sans Mono, the shipped family, for every surface including code.",
          kind: "type",
          mode: "single",
          options: [
            { id: "commit", name: "Commit Mono", desc: "The family the digits already use.", theory: "One mono for digits and for code means every numeric column in the product has the same advance, which is what makes a verdict table and an editor line agree; it is OFL and carries one weight, so emphasis in code comes from size alone.", demo: { stack: "'Commit Mono', monospace", latinW: 432, weights: 1 } },
            { id: "jetbrains", name: "JetBrains Mono", desc: "A coding face with more weights.", theory: "Two weights are available, so a comment and a keyword can differ by more than hue; its advance is the same 432 px as the others, so the counter-argument is licences and load, not metrics.", demo: { stack: "'JetBrains Mono', monospace", latinW: 432, weights: 2 } },
            { id: "plex-mono", name: "IBM Plex Mono", desc: "The mono from the Plex family.", theory: "Belongs to a superfamily, so a later switch of the text face to Plex would leave the pair consistent; with Inter as the text face it buys nothing today.", demo: { stack: "'IBM Plex Mono', monospace", latinW: 432, weights: 2 } },
            { id: "arundina", name: "Arundina Sans Mono", desc: "The shipped family, Thai and Latin in one.", theory: "The only candidate that sets Thai code comments in the same face as the Latin, which keeps a bilingual editor column aligned; it carries one weight and reads as prose when used at size, which is the cost it came with.", demo: { stack: "'Arundina Sans Mono', monospace", latinW: 434, weights: 1 } },
          ],
        },
        {
          id: "surface-ramp",
          title: "The surface ramp",
          scope: "both",
          question: "What are the panel tones a dark interface needs, and is the faint tone text or rule?",
          why:
            "The record states a ground, an ink, a muted tone and one border. `web/app.css` consumes five more names — surface, surface-2, surface-3, border-strong and faint — and a dark interface with editors, cards and wells needs them. " +
            "Measured on the recorded warm ground: ink mixed at 4, 7 and 10 percent gives #1d1a18, #23211e and #2a2724, each only 1.08 to 1.26 against the ground, while the shipped faint tone #6d7759 measures 3.95:1 and fails even AA if it carries text.",
          current: "An olive six-step ramp authored for #0f110c: surface #161a12 through #28301f, faint #6d7759 at 3.95:1 on the recorded ground.",
          kind: "palette",
          mode: "single",
          options: [
            { id: "ink-ramp", name: "Ink-mixed ramp, faint as text", desc: "Three steps of mixed ink, borders at 12 and 24 percent, faint bright enough for text.", theory: "Derived from two recorded values instead of hand-picked, so the ramp moves with the ground and the ink; the steps are 1.08 to 1.26 against the ground, which reads as a panel without drawing an outline.", demo: { surface: "#1d1a18", surface2: "#23211e", surface3: "#2a2724", border: "#2e2b28", borderStrong: "#373430", faint: "#ada395" } },
            { id: "two-tone", name: "One panel tone", desc: "A single surface step; no second or third.", theory: "Fewer tones mean fewer ways for two panels to look nested; a page that needs to nest a card inside a card has nowhere to go, and the shipped templates do nest the editor inside a page.", demo: { surface: "#1d1a18", surface2: "#1d1a18", surface3: "#1d1a18", border: "#2e2b28", borderStrong: "#484540", faint: "#ada395" } },
            { id: "accent-tint", name: "Accent-tinted panels", desc: "Panels carry a low accent tint instead of neutral ink.", theory: "Ties the surface to the recorded accent, so a panel reads as part of the product rather than as grey furniture; it spends the accent on decoration, which the one-accent answer reserves for action.", flag: "Touches decision 9: the accent marks what is actionable, and a panel is not actionable", demo: { surface: "#14231b", surface2: "#16281e", surface3: "#182f22", border: "#1d3a2a", borderStrong: "#2a5540", faint: "#ada395" } },
            { id: "shipped-warm", name: "The shipped ramp, re-authored warm", desc: "Six steps at the shipped spacings, shifted to the warm ground.", theory: "Keeps the rhythm the templates were drawn against, so the editor, cards and wells keep their current nesting depth; its faint tone is #8c8271 at 4.94:1, which fails the recorded 7:1 floor if faint carries text.", flag: "Touches decision 13: faint at 4.94:1 is under the recorded 7:1 floor", demo: { surface: "#1b1815", surface2: "#221e1a", surface3: "#2a251f", border: "#322c25", borderStrong: "#4a4438", faint: "#8c8271" } },
          ],
        },
        {
          id: "status-hues",
          title: "The four judgement hues",
          scope: "both",
          question: "Which four hues carry accepted, warning, wrong and information on the dark ground?",
          why:
            "The recorded status answer is a rule — a conventional hue with a glyph beside it — and it carries no hues of its own, so the four colours a learner sees on every submission were never decided. " +
            "Measured on the recorded ground: the shipped set is #9ae600, #e6c300, #ff6b6b and #6bb8ff, and the failure hue measures 6.73:1, under the recorded 7:1 floor. The four below are each lifted until they clear it.",
          current: "Green, amber, red and blue from the shipped token file; red measures 6.73:1 on the recorded ground.",
          kind: "palette",
          mode: "single",
          options: [
            { id: "ragb-lifted", name: "Conventional RAGB, lifted to 7:1", desc: "The familiar four, each raised until it clears the floor.", theory: "Keeps the hue every judge and traffic light already teaches, so nothing has to be relearned; the failure hue rises from #ff6b6b at 6.73 to #ff7373 at 7.08, which is a barely perceptible lift that buys the whole floor.", demo: { colors: ["#9deb00", "#ebc700", "#ff7373", "#6bb8ff"], ratios: [12.74, 11.3, 7.08, 8.83] } },
            { id: "shipped", name: "The shipped four", desc: "What the product uses today.", theory: "Nothing to change and the palette is already familiar; the failure hue sits at 6.73:1, so the one state a learner most needs to read is the one that misses the recorded floor.", flag: "Touches decision 13: the failure hue is 6.73:1 against the recorded 7:1", demo: { colors: ["#9ae600", "#e6c300", "#ff6b6b", "#6bb8ff"], ratios: [12.18, 10.83, 6.73, 8.83] } },
            { id: "okabe-lifted", name: "Okabe–Ito, lifted to 7:1", desc: "The colour-blind-safe set, raised to the floor.", theory: "Engineered for deuteranopia and protanopia, so the four separate for the eight percent of men who cannot split red from green; each hue loses its familiar meaning, which the glyph has to carry and the label has to teach.", demo: { colors: ["#00b584", "#eba200", "#ff780d", "#08a6ff"], ratios: [7.07, 8.63, 7.07, 7.04] } },
            { id: "two-tone", name: "One hue for pass, one for fail", desc: "Accepted in green; every other state in amber-red.", theory: "Two hues carry the only distinction a learner acts on — submit again or not — so classification is instant and the palette is provably colour-blind safe; it also loses the difference between a warning and a wrong answer, which a verdict does need to make.", demo: { colors: ["#9deb00", "#ff9f1c", "#ff7a5c", "#ffb45c"], ratios: [12.74, 9.4, 7.4, 10.2] } },
          ],
        },
        {
          id: "muted-tone",
          title: "The muted tone against the contrast floor",
          scope: "both",
          question: "The muted tone measures 6.60:1 and the floor is 7:1 — which gives way?",
          why:
            "One value in the record breaks another: the ground decision's muted tone is #a3988a, which measures 6.60:1 on #141210, and the contrast decision set 7:1 for text. " +
            "The tone carries secondary text — crumbs, metadata, captions — after the rank decision, so one of the two has to move, and neither moves by itself.",
          current: "Muted #a3988a at 6.60:1, kept as text by the shipped tokens, while the record asks for 7:1.",
          kind: "palette",
          mode: "single",
          options: [
            { id: "darken", name: "Darken the tone to clear 7:1", desc: "Muted becomes #ada395 at 7.52:1.", theory: "Keeps the floor where it is and the tone stays available for text; the cost is that a secondary tone only 7.52:1 from the ground is visibly less quiet, which is what a muted tone exists to be.", demo: { muted: "#ada395", ratio: 7.52, floor: 7 } },
            { id: "restate", name: "Restate the floor for secondary text", desc: "Muted stays #a3988a; text at 4.5:1 is allowed for secondary roles.", theory: "Keeps the quiet tone and makes the record say what it already does; the cost is that the floor stops being one number, and a reader can no longer check a single value against it.", demo: { muted: "#a3988a", ratio: 6.6, floor: 4.5 } },
            { id: "rules-only", name: "Muted stops carrying text", desc: "Muted becomes a rule and border tone; text uses ink and the darker body tone only.", theory: "The floor is untouched and the tone keeps its quiet role as a divider; the cost is that crumbs and metadata lose their own tone and must borrow body ink, which flattens the rank the text hierarchy just set.", demo: { muted: "#a3988a", ratio: 6.6, floor: 3, nonText: true } },
            { id: "split", name: "Two tones: quiet text and quiet rule", desc: "Text gets #ada395 at 7.52:1; rules keep #8c8271 at 4.94:1.", theory: "Each role gets the value its floor allows, and a build no longer has to guess which of the two a call site means; the cost is one more token and a rule about when to use which.", demo: { muted: "#ada395", rule: "#8c8271", ratio: 7.52, ruleRatio: 4.94, floor: 7 } },
          ],
        },
        {
          id: "statement-language",
          title: "The statement in another language",
          scope: "learner",
          question: "How does a learner read a statement in a language other than the page's?",
          why:
            "The page's system language is fixed by the address prefix, and a statement is the one thing a learner may need in a different language from the interface. The statement's language is its own variable at the end of the address, so a reader can keep a Thai interface and read the statement in English without changing the system language.",
          current: "The statement follows the page's locale; there is no way to ask for it in another language on its own.",
          kind: "io",
          mode: "single",
          options: [
            { id: "on-statement", name: "A control on the statement", desc: "One small language control at the statement's own heading; the address gains a variable at the end.", theory: "The choice sits where the need appears, so a reader who cannot follow the statement finds it without leaving the page; it puts a control inside the reading area and adds a second language selector to a page that already has one in the header.", demo: { type: "stmt-own" } },
            { id: "in-header", name: "A second control in the header", desc: "The header carries the page language and the statement language side by side.", theory: "Both variables are in one place and neither competes with the reading area; it asks a learner to understand that a page has two languages before they have read anything, and widens the header for every page.", demo: { type: "stmt-header" } },
            { id: "side-by-side", name: "Both languages, side by side", desc: "The statement is shown in both, with no choice at all.", theory: "Nothing to choose and nothing to hide, and it is the most useful shape for a learner using one language to learn the other; it doubles the statement's height and forces a reading order on a reader who wanted only one of them.", demo: { type: "stmt-both" } },
            { id: "address-only", name: "Only in the address", desc: "No control anywhere: the statement's language is a variable a link can carry.", theory: "Keeps every page free of a second selector and lets a teacher hand out links that open in the language they intend; a learner who does not read addresses cannot change it, so a link is the only route.", demo: { type: "stmt-addr" } },
          ],
        },
        {
          id: "orientation-line",
          title: "What the table tells a reader above its first row",
          scope: "learner",
          question: "What line sits between the page heading and the table's first row?",
          why:
            "The heading names the page; the rows carry four facts and no names of their own. GOV.UK asks a table for a caption that describes it the way a heading would, Deque records what a table without a description does to a non-sighted reader, and NN/g finds that a reader on a small screen needs to know what they are scanning before they scan it. The question is which of those becomes one line, and whether that line is also the result count.",
          current: "No caption, no count: the level filter sits between the heading and the first row, and the table itself has a header row of two names.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "count", name: "The result count", desc: "One line: how many rows the current filter matched.", theory: "The shortest orientation that earns its place: it tells a reader whether to scan or to narrow, and it doubles as the filter's feedback. It does not say what the table is, so a reader who lands mid-page from a link still has to look up at the heading.", demo: { type: "count" } },
            { id: "caption-count", name: "A caption line, with the count", desc: "Stage 2 tasks that match your topics · 24 — one sentence naming the table and its size.", theory: "Gives the table its own name and its size in one line, which is what a caption is for, and it survives a scroll or a link that drops the reader into the middle; it repeats the heading in words, and a caption that repeats a heading becomes noise on every visit.", demo: { type: "caption-count" } },
            { id: "heading-only", name: "Nothing: the heading names it", desc: "The page heading names the table and no line sits above the first row.", theory: "The fewest words and the calmest page; a reader who arrives mid-table gets no name and no size, and an assistive reader gets a table with nothing to announce it.", demo: { type: "heading-only" } },
          ],
        },
        {
          id: "paging",
          title: "Whether the bank is paged, and what the pager says",
          scope: "learner",
          question: "Is the bank one endless list, a paged list, or a list that grows on demand?",
          why:
            "The bank returns every task the filter matches: read_task_list takes no limit and the template has no pager, so the count and the row count are the same fact today. A paged list puts the count where a reader acts on it — the range they are looking at — and it makes the table's size independent of how many rows a stage holds.",
          current: "No paging and no pager: every matching task is rendered into one table, and nothing states how many there are.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "bar", name: "Paged, with a pager bar", desc: "Showing 1–20 of 84, then First · ‹ Prev · page 1 of 5 · Next › · Last, and 20 per page on the right.", theory: "The count and the position are the same line, so a reader knows how much they are not seeing and can jump to it; a page change must return the list to its top and keep the filters, and a reader who lands on page 3 of a filtered set is looking at a subset of a subset.", demo: { type: "bar" } },
            { id: "load-more", name: "Grows on demand", desc: "Showing 20 of 84, then a Show 20 more control under the rows.", theory: "No page numbers and no state to restore, and the reader keeps their place as rows are added; the count never tells them where they are in the set, and the last rows of a long list are a lot of clicking.", demo: { type: "load-more" } },
            { id: "none", name: "One list, no paging", desc: "Every matching task in one table, as today.", theory: "The simplest and the honest: nothing hides, the count is the row count, and search inside the page works; a stage with hundreds of tasks becomes a scroll nobody finishes.", demo: { type: "none" } },
          ],
        },
        {
          id: "pager-anatomy",
          title: "What the pager is made of",
          scope: "learner",
          question: "Which controls does the pager carry, and where does the count sit among them?",
          why:
            "Paging is recorded; its anatomy is not. A pager can be a row of page numbers, a range with four step controls, a compact prev/next pair, or a range with a box to type a page. Each one answers a different reader: a jumper, a stepper, or someone who only wants the next page, and each costs a different amount of width under the table.",
          current: "No pager at all; the bank renders every matching task into one table.",
          kind: "plain",
          mode: "single",
          options: [
            { id: "controls-range", name: "Range, then four step controls", desc: "Showing 1–20 of 84, then First · ‹ Prev · page 1 of 5 · Next › · Last.", theory: "Every route is one click and the count is stated in the same line, which is the shape the operator named; four controls plus a count is the widest of the four and spends the right side on a page-size control as well.", demo: { type: "controls-range" } },
            { id: "numbers", name: "Page numbers", desc: "‹ · 1 · 2 · 3 · … · 5 · › with the range above.", theory: "A reader can jump to any nearby page in one click and sees how many there are at a glance; with many pages the numbers have to truncate, and a truncation hides exactly the pages a jumper wanted.", demo: { type: "numbers" } },
            { id: "compact", name: "Prev, position, next", desc: "‹ Prev · 1 of 5 · Next › with the range stated above the table.", theory: "The least width and the least to misread, and it is what a phone can hold; there is no first or last, so a reader at page 4 of 20 can only walk there one press at a time.", demo: { type: "compact" } },
            { id: "jump", name: "Range, a page box, and steps", desc: "Showing 1–20 of 84, a box to type a page, then ‹ Prev · Next › and Last.", theory: "A reader who knows where they want to go types it; a typed box is a form control in a navigation row, it needs validation and an error state, and it is the heaviest thing under a table.", demo: { type: "jump" } },
          ],
        },
      ],
    },
  ],
};
