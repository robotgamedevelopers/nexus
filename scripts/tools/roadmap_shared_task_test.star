load("tools/roadmap.star", "parse_roadmap", "render_area_table")

def test_nested_area_shared_task():
    # v1.0.80 Roadmap.Cell checks every distinct leaf. Repeating a done
    # task across different rows cannot make the one todo task disappear.
    rows = ['("r%d" "Row %d")' % (i, i) for i in range(12)]
    cells = ['("r%d" "c" "passed")' % i for i in range(1, 12)]
    for first in [False, True]:
        pending = ['("r0" "c" "pending")']
        ordered = pending + cells if first else cells + pending
        data = """(:schema 1 :root "outer" :page (:roadmaps ("outer"))
 :nodes
 ((:id "outer" :type :roadmap :title "Summary"
   :rows (("all" "All")) :columns (("c" "Ready"))
   :cells (("all" "c" "inner")))
  (:id "inner" :type :roadmap :title "Details"
   :rows (%s) :columns (("c" "Ready")) :cells (%s))
  (:id "pending" :type :task :title "Pending" :state :todo)
  (:id "passed" :type :task :title "Passed" :state :done :evidence ("passed_test"))))""" % (" ".join(rows), " ".join(ordered))
        parsed = parse_roadmap(data)
        if not parsed["ok"]:
            fail(parsed["reason"])
        table = render_area_table(parsed["roadmap"], "outer", "roadmap.sexp")
        if "| All | ❌ |" not in table or "| complete | 0% |" not in table:
            fail("Expected incomplete summary at 0%% (todo first=%s), got:\n%s" % (first, table))
