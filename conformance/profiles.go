package main

// Built-in test profiles (compact protocol spec section 2): a device may send "profile": {number, version, hash}
// in hello instead of its capability document. The conformance server knows two, numbered in the platform range
// (1-999), as wire tables in the shape control answers on announce (agentruntime-mcp-go relay/edgecodec Table, the
// "tables.profile" entry of test/vectors/compact_frames.json):
//
//	901  profile_901.json  the base test device (relay1) and, for the -compact checks, resource "types"
//	902  profile_902.json  the reliability test device (rel)
//
// The hash a device must send is pinned below. It is NOT control's wire hash (SHA-256 of the RFC 8785 projection,
// spec 2.4): for conformance it is only a stable value, the first 8 bytes of SHA-256 of the table file with its line
// endings as LF. TestProfileHashesPinned fails when a file changes without its pin; client test builds copy the pins
// from PORTING.md section 4.
//
// A profile hello is refused as control refuses it: unknown_profile (number or version not found), profile_mismatch
// (the hash differs), each followed by a close. The capability document the checks validate against is expanded
// from the table: JSON Schemas generated from the typed fields (spec 2.1), every command class "final" (the table
// carries no classes; the checks do not depend on them).

import (
	"bytes"
	"crypto/sha256"
	_ "embed"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"sort"

	"github.com/agentruntime-io/agentruntime-mcp-go/relay/edgecodec"
)

//go:embed profile_901.json
var profile901JSON []byte

//go:embed profile_902.json
var profile902JSON []byte

// pinnedProfileHashes are the hashes devices send for the built-in profiles (see the package comment).
var pinnedProfileHashes = map[int64]string{
	901: "f57b1e6e36914ee9",
	902: "c9d48d72082ddb82",
}

type profileDef struct {
	number  int64
	version int
	hash    string // 16 hex characters
	table   *edgecodec.Table
	doc     json.RawMessage // the capability document expanded from the table
}

var builtinProfiles = mustLoadProfiles()

// profileFileHash is the first 8 bytes of SHA-256 of a table file with CRLF line endings turned into LF, as hex.
func profileFileHash(b []byte) string {
	sum := sha256.Sum256(bytes.ReplaceAll(b, []byte("\r\n"), []byte("\n")))
	return hex.EncodeToString(sum[:8])
}

func mustLoadProfiles() map[int64]*profileDef {
	out := map[int64]*profileDef{}
	for _, raw := range [][]byte{profile901JSON, profile902JSON} {
		p, err := loadProfile(raw)
		if err != nil {
			panic(err)
		}
		out[p.number] = p
	}
	return out
}

func loadProfile(raw []byte) (*profileDef, error) {
	var t edgecodec.Table
	if err := json.Unmarshal(raw, &t); err != nil {
		return nil, fmt.Errorf("profile table: %w", err)
	}
	if t.Profile == nil || t.Mode != edgecodec.ModeProfile {
		return nil, fmt.Errorf("profile table without mode profile and a profile number")
	}
	p := &profileDef{number: t.Profile.Number, version: t.Profile.Version, hash: profileFileHash(raw)}
	t.Profile.Hash = p.hash
	p.table = &t
	doc, err := profileDocument(&t)
	if err != nil {
		return nil, fmt.Errorf("profile %d: %w", p.number, err)
	}
	p.doc = doc
	return p, nil
}

// resolveProfile applies control's announce rules to a hello's profile reference: the code is "" when accepted.
func resolveProfile(raw json.RawMessage) (*profileDef, string, string) {
	var ref struct {
		Number  int64  `json:"number"`
		Version int    `json:"version"`
		Hash    string `json:"hash"`
	}
	if json.Unmarshal(raw, &ref) != nil || ref.Number <= 0 || ref.Version <= 0 || len(ref.Hash) != 16 {
		return nil, "invalid_hello", `profile must be {"number", "version", "hash": 16 hex characters}`
	}
	p := builtinProfiles[ref.Number]
	if p == nil || p.version != ref.Version {
		return nil, "unknown_profile", fmt.Sprintf("profile %d version %d is not known (the conformance server knows 901 and 902, version 1)", ref.Number, ref.Version)
	}
	if pin := pinnedProfileHashes[p.number]; ref.Hash != pin {
		return nil, "profile_mismatch", fmt.Sprintf("profile %d version %d has hash %s, the hello says %s", p.number, p.version, pin, ref.Hash)
	}
	return p, "", ""
}

// profileDocument expands a wire table into the capability document a device would have announced (spec 2.1:
// input_schema from args, payload_schema from event fields, state_schema from the state fields).
func profileDocument(t *edgecodec.Table) (json.RawMessage, error) {
	type cmdDoc struct {
		Class       string         `json:"class"`
		InputSchema map[string]any `json:"input_schema"`
	}
	type evDoc struct {
		PayloadSchema map[string]any `json:"payload_schema"`
	}
	type resDoc struct {
		Key          string            `json:"key"`
		ResourceType string            `json:"resource_type"`
		Commands     map[string]cmdDoc `json:"commands,omitempty"`
		Events       map[string]evDoc  `json:"events,omitempty"`
		StateSchema  map[string]any    `json:"state_schema,omitempty"`
	}
	res := append([]edgecodec.Resource(nil), t.Resources...)
	sort.Slice(res, func(i, j int) bool { return res[i].Index < res[j].Index })
	var out []resDoc
	for _, r := range res {
		d := resDoc{Key: r.Key, ResourceType: "device"}
		for _, c := range r.Commands {
			if d.Commands == nil {
				d.Commands = map[string]cmdDoc{}
			}
			d.Commands[c.Name] = cmdDoc{Class: "final", InputSchema: objectSchema(c.Args)}
		}
		for _, e := range r.Events {
			if d.Events == nil {
				d.Events = map[string]evDoc{}
			}
			d.Events[e.Name] = evDoc{PayloadSchema: objectSchema(e.Fields)}
		}
		if len(r.State) > 0 {
			d.StateSchema = objectSchema(r.State)
		}
		out = append(out, d)
	}
	return json.Marshal(map[string]any{"resources": out})
}

func objectSchema(fields []edgecodec.Field) map[string]any {
	props := map[string]any{}
	var required []string
	for _, f := range fields {
		props[f.Name] = fieldSchema(f)
		if f.Required {
			required = append(required, f.Name)
		}
	}
	s := map[string]any{"type": "object", "properties": props}
	if len(required) > 0 {
		s["required"] = required
	}
	return s
}

func fieldSchema(f edgecodec.Field) map[string]any {
	switch f.Type {
	case "bool":
		return map[string]any{"type": "boolean"}
	case "int", "int8", "int16", "int32", "int64":
		return map[string]any{"type": "integer"}
	case "uint", "uint8", "uint16", "uint32", "uint64":
		return map[string]any{"type": "integer", "minimum": 0}
	case "float", "float32", "float64":
		return map[string]any{"type": "number"}
	case "string":
		return map[string]any{"type": "string"}
	case "bytes":
		return map[string]any{"type": "string", "contentEncoding": "base64"}
	case "enum":
		return map[string]any{"type": "string", "enum": f.Values}
	case "array":
		s := map[string]any{"type": "array"}
		if f.Items != nil {
			s["items"] = fieldSchema(*f.Items)
		}
		return s
	case "object":
		return objectSchema(f.Fields)
	}
	return map[string]any{} // any
}
