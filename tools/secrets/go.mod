module nexus.local/secrets

go 1.26.0

require (
	github.com/stretchr/testify v1.12.1
	golang.org/x/sys v0.48.0
)

require (
	go.yaml.in/yaml/v3 v3.0.5 // indirect
	gopkg.in/yaml.v3 v3.0.1
)

require (
	nexus.local/capabilities v0.0.0
	nexus.local/program v0.0.0
)

replace (
	nexus.local/capabilities => ../capabilities
	nexus.local/program => ../program
)
