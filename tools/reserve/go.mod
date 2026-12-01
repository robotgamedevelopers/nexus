module nexus.local/reserve

go 1.23

require (
	nexus.local/capabilities v0.0.0
	nexus.local/program v0.0.0
)

replace (
	nexus.local/capabilities => ../capabilities
	nexus.local/program => ../program
)
