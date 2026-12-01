module nexus.local/nexusgo

go 1.26.0

require (
	nexus.local/nova v0.0.0
	nexus.local/reserve v0.0.0
	nexus.local/sprint v0.0.0
)

require (
	nexus.local/capabilities v0.0.0 // indirect
	nexus.local/program v0.0.0 // indirect
)

replace (
	nexus.local/capabilities => ../capabilities
	nexus.local/nova => ../nova
	nexus.local/program => ../program
	nexus.local/reserve => ../reserve
	nexus.local/sprint => ../sprint
)
