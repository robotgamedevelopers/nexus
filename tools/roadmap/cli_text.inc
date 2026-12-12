static const char k_banner[] = R"RM(nova-roadmap: writes the feature tables in ROADMAP.md from docs/roadmap.sexp, and checks them for drift

how it works: the data (docs/roadmap.sexp, plus the evidence overlay docs/roadmap-evidence/*.sexp)
is a graph of tasks, read as data and never evaluated. Each area of the roadmap is one table:
a row per feature, a ✅/❌ cell per column, a complete row and a link to the data. A cell is ✅
only when every task under it is :done with :evidence (a test or a commit).
In ROADMAP.md each table sits between two marker lines,
  <!-- nova-work:<area id>:start -->
  <!-- nova-work:<area id>:end -->
and only the bytes between them are generated. Everything else on the page (title, headings,
prose) is written by hand and kept exactly as it is. When ROADMAP.md does not exist, render
writes a starter page with a heading and a marker pair per area.

usage:
  nova-roadmap example [--out docs/roadmap.sexp] [--dry-run]
  nova-roadmap render [--file docs/roadmap.sexp] [--out ROADMAP.md] [--evidence DIR] [--dry-run]
  nova-roadmap check [--file docs/roadmap.sexp] [--out ROADMAP.md] [--evidence DIR]
  nova-roadmap version
  nova-roadmap help [example | render | check | form]

The data's shape, with a worked example: nova-roadmap help form

exit codes: 0 done (render) or up to date (check); 1 drift (check: a table is not what the
data renders, or the page is missing); 2 refused (the data or the page is malformed, or a
bad invocation; the first problem found is named, with what to fix).

example (a first run, in a repository's root):
  nova-roadmap example
  nova-roadmap render
  nova-roadmap check
)RM";
static const char k_help_example[] = R"RM(usage: nova-roadmap example [--out docs/roadmap.sexp] [--dry-run]

Writes a starter data file (the worked example of nova-roadmap help form), making its
directory. It never writes over a file that is there.

flags:
  --out <path>  the data file to create (default docs/roadmap.sexp)
  --dry-run     say what would be written, and write nothing
)RM";
static const char k_help_render[] = R"RM(usage: nova-roadmap render [--file docs/roadmap.sexp] [--out ROADMAP.md] [--evidence DIR] [--dry-run]

Renders each area's table and writes it between the area's markers in the page. Every
byte outside the markers is kept. The page must hold exactly one marker pair per area of
:page :roadmaps, in that order; when the page does not exist, a starter page is written.

flags:
  --file <path>      the data (default docs/roadmap.sexp)
  --out <path>       the page (default ROADMAP.md)
  --evidence <dir>   the evidence overlay (default roadmap-evidence/ beside --file, when it exists)
  --dry-run          render, and write nothing
)RM";
static const char k_help_check[] = R"RM(usage: nova-roadmap check [--file docs/roadmap.sexp] [--out ROADMAP.md] [--evidence DIR]

The drift gate, for CI: renders the tables and compares the page on disk with the result,
byte for byte. Writes nothing. Exit 1 when they differ or the page is missing; the remedy
is nova-roadmap render, then commit the page.

flags:
  --file <path>      the data (default docs/roadmap.sexp)
  --out <path>       the page (default ROADMAP.md)
  --evidence <dir>   the evidence overlay (default roadmap-evidence/ beside --file, when it exists)
)RM";
static const char k_example_data[] = R"RM(; docs/roadmap.sexp: the data the tables in ROADMAP.md are generated from (nova-roadmap render).
(:schema 1
 :root "goal"
 :page (:roadmaps ("protocol" "clients"))
 :nodes
 ((:id "goal" :type :work-set :children ("protocol" "clients"))
  (:id "protocol" :type :roadmap :title "Protocol"
   :rows (("connect" "Connect tokens") ("ipv6" "IPv6" :later t))
   :columns (("done" "done"))
   :cells (("connect" "done" "t-connect") ("ipv6" "done" "t-ipv6")))
  (:id "t-connect" :type :task :title "Connect tokens" :state :done
   :evidence ("token_test.go: TestConnectToken" "commit 1a2b3c4"))
  (:id "t-ipv6" :type :task :title "IPv6" :state :todo)
  (:id "clients" :type :roadmap :title "Clients"
   :rows (("connect" "Connect") ("send" "Send and receive"))
   :columns (("go" "Go") ("cs" "C#"))
   :cells (("connect" "go" "go-connect") ("connect" "cs" "cs-connect")
           ("send" "go" "go-send") ("send" "cs" "cs-send")))
  (:id "go-connect" :type :task :title "Go client connects" :state :done :evidence ("client_test.go: TestConnect"))
  (:id "cs-connect" :type :task :title "C# client connects" :state :doing)
  (:id "go-send" :type :work-set :children ("go-send-reliable" "go-send-unreliable"))
  (:id "go-send-reliable" :type :task :title "Go reliable send" :state :done :evidence ("send_test.go: TestReliable"))
  (:id "go-send-unreliable" :type :task :title "Go unreliable send" :state :todo)
  (:id "cs-send" :type :task :title "C# send and receive" :state :unknown)))
)RM";
static const char k_form_0[] = R"RM(The data, docs/roadmap.sexp: one (:key value ...) list. A worked example, two areas,
the first with one "done" column, the second with an axis (here, languages) as its columns:

)RM";
// form piece indent
static const char k_form_1[] = R"RM(

The nodes:
  :task      a piece of work, with :state :unknown, :todo, :doing or :done. A :done task
             must carry :evidence, a list naming the test or commit that proves it.
  :work-set  a group of nodes, :children ("<id>" ...): a cell that needs several tasks.
  :roadmap   an area: one table. :title is its heading on a starter page.
             :rows     (("<row id>" "<feature>") ...); a row may end with :later t, which
                       renders "(later)" after the feature.
             :columns  (("<column id>" "<column title>") ...): ("done" "done"), or one per
                       language, platform, driver or mode.
             :cells    (("<row id>" "<column id>" "<task or work-set id>") ...): one for
                       every row and column.
:root names the node every area is reached from (a work-set holding the areas).
:page (:roadmaps (...)) lists the areas in page order, and holds nothing else.

The rule: a cell is ✅ only when every task under it is :done with non-blank :evidence.
:unknown, :todo and :doing all render ❌; the difference is for people reading the data.
The complete row is the share of ✅ cells in each column, rounded down; a :later row counts.
Every node is checked, whether or not a cell reaches it (a :done task anywhere needs
:evidence), but only the areas in :page are rendered.
Nodes may carry other keys (notes, links, metadata); they are kept and not rendered.
Prose is never data: a :text on an area, or a :page key other than :roadmaps, is refused.
Titles may not hold | or a newline. Comments run from ; to the end of the line.
The reader refuses #, ', )RM";
static const char k_form_2[] = R"RM(`)RM";
static const char k_form_3[] = R"RM(, , and \ outside strings: the file is data, never a program.

The evidence overlay, docs/roadmap-evidence/*.sexp (--evidence names another directory):
any number of entries, one after another with no list around them, applied in file-name
order (files starting with . are skipped). An entry sets the task's :state, and its
:evidence when given; other keys (:note) are kept and not rendered. One bad entry (an id
that is no task, a :done without :evidence) refuses the whole run, and nothing is written.

  ; docs/roadmap-evidence/protocol.sexp
  (:id "t-ipv6" :state :done :evidence ("ipv6_test.go: TestIPv6"))
  (:id "cs-connect" :state :done :evidence ("ClientTests.cs: Connect"))

The page, ROADMAP.md: everything is written by hand except what sits between each area's
marker lines, which render writes. For the example above:

  # Example roadmap

  What this project is, in your own words.

  ## Protocol

  <!-- nova-work:protocol:start -->

  | feature | done |
  |---|:---:|
  | Connect tokens | ✅ |
  | IPv6 (later) | ❌ |
  | complete | 50% |

  [Source data](docs/roadmap.sexp)

  <!-- nova-work:protocol:end -->

  ## Clients
  ...

To start: nova-roadmap example, then nova-roadmap render (which writes a starter page),
then edit the page's text by hand. After a data change: nova-roadmap render, and commit
both. In CI: nova-roadmap check.

A page you already have: render refuses it until it holds the marker pairs. Paste one
pair per area, each marker on a line of its own, in :page order, where each table goes;
render's refusal prints the lines to paste. Then nova-roadmap render fills them.
)RM";
