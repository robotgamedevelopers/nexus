module nexus.local/nova

go 1.24

require (
	nexus.local/capabilities v0.0.0
	nexus.local/program v0.0.0
)

replace (
	nexus.local/capabilities => ../capabilities
	nexus.local/program => ../program
)
