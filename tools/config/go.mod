module nexus.local/config

go 1.26.0

require (
	nexus.local/capabilities v0.0.0
	nexus.local/program v0.0.0
)

replace (
	nexus.local/capabilities => ../capabilities
	nexus.local/program => ../program
)
