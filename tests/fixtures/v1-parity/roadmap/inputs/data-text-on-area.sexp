(:schema 1
 :root "all"
 :page (:roadmaps ("beacon"))
 :nodes
 ((:id "all" :type :work-set :children ("beacon"))
  (:id "beacon" :type :roadmap :title "Beacon" :text "prose is never data"
   :rows (("lamp" "Lamp rotation"))
   :columns (("done" "done"))
   :cells (("lamp" "done" "t-lamp")))
  (:id "t-lamp" :type :task :title "Lamp rotation" :state :todo)))
