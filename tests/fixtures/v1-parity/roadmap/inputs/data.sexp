; Synthetic roadmap for the v1-parity fixture: invented project, invented ids.
(:schema 1
 :root "all"
 :page (:roadmaps ("beacon" "ports"))
 :nodes
 ((:id "all" :type :work-set :children ("beacon" "ports"))
  (:id "beacon" :type :roadmap :title "Beacon"
   :rows (("lamp" "Lamp rotation") ("fog" "Fog horn" :later t))
   :columns (("done" "done"))
   :cells (("lamp" "done" "t-lamp") ("fog" "done" "t-fog")))
  (:id "t-lamp" :type :task :title "Lamp rotation" :state :done
   :evidence ("lamp_test.go: TestRotate"))
  (:id "t-fog" :type :task :title "Fog horn" :state :todo)
  (:id "ports" :type :roadmap :title "Ports"
   :rows (("dock" "Docking") ("tide" "Tide table"))
   :columns (("north" "North") ("south" "South"))
   :cells (("dock" "north" "n-dock") ("dock" "south" "s-dock")
           ("tide" "north" "n-tide") ("tide" "south" "s-tide")))
  (:id "n-dock" :type :task :title "North docking" :state :done :evidence ("dock_test.go: TestNorth"))
  (:id "s-dock" :type :task :title "South docking" :state :doing)
  (:id "n-tide" :type :work-set :children ("n-tide-read" "n-tide-write"))
  (:id "n-tide-read" :type :task :title "North tide read" :state :done :evidence ("tide_test.go: TestRead"))
  (:id "n-tide-write" :type :task :title "North tide write" :state :todo)
  (:id "s-tide" :type :task :title "South tide table" :state :unknown)))
