module nexus.local/nexusgo

go 1.26.0

require (
	nexus.local/cairn v0.0.0
	nexus.local/config v0.0.0
	nexus.local/nova v0.0.0
	nexus.local/reserve v0.0.0
	nexus.local/roadmap v0.0.0
	nexus.local/sandbox v0.0.0
	nexus.local/secrets v0.0.0
	nexus.local/sprint v0.0.0
	nexus.local/toolkit v0.0.0
)

require (
	golang.org/x/sys v0.48.0 // indirect
	gopkg.in/yaml.v3 v3.0.1 // indirect
	nexus.local/capabilities v0.0.0 // indirect
	nexus.local/program v0.0.0 // indirect
)

replace (
	nexus.local/cairn => ../cairn
	nexus.local/capabilities => ../capabilities
	nexus.local/config => ../config
	nexus.local/nova => ../nova
	nexus.local/program => ../program
	nexus.local/reserve => ../reserve
	nexus.local/roadmap => ../roadmap
	nexus.local/sandbox => ../sandbox
	nexus.local/secrets => ../secrets
	nexus.local/sprint => ../sprint
	nexus.local/toolkit => ../toolkit
)
