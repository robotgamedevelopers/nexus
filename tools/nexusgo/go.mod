module nexus.local/nexusgo

go 1.23

require nexus.local/reserve v0.0.0

require (
	nexus.local/capabilities v0.0.0 // indirect
	nexus.local/program v0.0.0 // indirect
)

replace (
	nexus.local/capabilities => ../capabilities
	nexus.local/program => ../program
	nexus.local/reserve => ../reserve
)
