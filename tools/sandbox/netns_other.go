//go:build !linux

package main

// relayHookFor: only Linux relays; macOS's sandbox-exec names the address itself.
func relayHookFor(*wall) (childHook, *refusal) { return nil, nil }
