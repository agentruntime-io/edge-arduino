package main

// The capability document rules of the platform, as it applies them when a device announces itself: unknown fields
// refused, names ^[a-z][a-z0-9_]{0,62}$, at most 32 resources and 32 commands and 32 events per resource, classes read_only/undoable/final (missing = final), every schema a JSON
// object of at most 16 KB that compiles as JSON Schema draft 2020-12 with only local references, the whole document
// at most 128 KB. Protocol v2 (reliability spec 3.2): per command delivery, max_queue_s, tracking, retry and
// max_trigger_age_s (stricter overrides only); per event durability, fallback, overflow and max_age_s; per resource
// state_history.

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"net/url"
	"regexp"
	"sort"
	"strings"

	"github.com/santhosh-tekuri/jsonschema/v6"
)

const (
	maxDocumentBytes = 128 * 1024
	maxSchemaBytes   = 16 * 1024
	maxResources     = 32
	maxCommands      = 32
	maxEvents        = 32
	maxNameRunes     = 200
	maxDescRunes     = 1000
	draft2020        = "https://json-schema.org/draft/2020-12/schema"
)

var namePattern = regexp.MustCompile(`^[a-z][a-z0-9_]{0,62}$`)

type document struct {
	Resources []resourceDoc `json:"resources"`
}

type resourceDoc struct {
	Key          string             `json:"key"`
	ResourceType string             `json:"resource_type"`
	Name         string             `json:"name,omitempty"`
	Commands     map[string]command `json:"commands,omitempty"`
	Events       map[string]event   `json:"events,omitempty"`
	StateSchema  json.RawMessage    `json:"state_schema,omitempty"`
	StateHistory string             `json:"state_history,omitempty"`
	MCPURL       string             `json:"mcp_url,omitempty"`

	compiledState  *jsonschema.Schema
	compiledEvents map[string]*jsonschema.Schema
	compiledInputs map[string]*jsonschema.Schema
}

type command struct {
	Description    string          `json:"description,omitempty"`
	Class          string          `json:"class"`
	InputSchema    json.RawMessage `json:"input_schema"`
	Delivery       string          `json:"delivery,omitempty"`
	MaxQueueS      *int            `json:"max_queue_s,omitempty"`
	Tracking       string          `json:"tracking,omitempty"`
	Retry          string          `json:"retry,omitempty"`
	MaxTriggerAgeS *int            `json:"max_trigger_age_s,omitempty"`
}

type event struct {
	Description   string          `json:"description,omitempty"`
	PayloadSchema json.RawMessage `json:"payload_schema,omitempty"`
	Durability    string          `json:"durability,omitempty"`
	Fallback      string          `json:"fallback,omitempty"`
	Overflow      string          `json:"overflow,omitempty"`
	MaxAgeS       *int            `json:"max_age_s,omitempty"`
}

// The presets' dimensions (reliability spec 3.1): what a declaration may only make stricter.
var presetTracking = map[string]string{"online_only": "volatile", "queue_until_expiry": "volatile", "desired_state": "volatile", "confirmed": "journal"}
var presetRetry = map[string]string{"online_only": "never", "queue_until_expiry": "proven_not_executed", "desired_state": "idempotent", "confirmed": "proven_not_executed"}

func defaultPreset(class string) string {
	switch class {
	case "read_only":
		return "online_only"
	case "undoable":
		return "queue_until_expiry"
	}
	return "confirmed"
}

// parseDocument decodes and validates a capability document and compiles its schemas.
func parseDocument(raw []byte) (*document, []string) {
	if len(raw) > maxDocumentBytes {
		return nil, []string{fmt.Sprintf("document is %d bytes; at most %d", len(raw), maxDocumentBytes)}
	}
	var doc document
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&doc); err != nil {
		return nil, []string{"not a valid capability document: " + strings.TrimPrefix(err.Error(), "json: ")}
	}
	var problems []string
	add := func(path, format string, args ...any) {
		problems = append(problems, path+": "+fmt.Sprintf(format, args...))
	}
	if len(doc.Resources) > maxResources {
		add("resources", "at most %d resources, got %d", maxResources, len(doc.Resources))
	}
	seen := map[string]bool{}
	for i := range doc.Resources {
		r := &doc.Resources[i]
		p := fmt.Sprintf("resources[%d]", i)
		if !namePattern.MatchString(r.Key) {
			add(p+".key", "must match %s", namePattern)
		} else if seen[r.Key] {
			add(p+".key", "duplicate resource key %q", r.Key)
		}
		seen[r.Key] = true
		if r.ResourceType == "" {
			r.ResourceType = "device"
		}
		if r.ResourceType != "device" && r.ResourceType != "mcp_server" {
			add(p+".resource_type", "must be device or mcp_server")
		}
		if len([]rune(r.Name)) > maxNameRunes {
			add(p+".name", "at most %d characters", maxNameRunes)
		}
		if len(r.Commands) > maxCommands {
			add(p+".commands", "at most %d commands, got %d", maxCommands, len(r.Commands))
		}
		if len(r.Events) > maxEvents {
			add(p+".events", "at most %d events, got %d", maxEvents, len(r.Events))
		}
		if r.ResourceType == "mcp_server" {
			if len(r.Commands) > 0 {
				add(p+".commands", "an mcp_server resource declares no commands")
			}
			if u, err := url.Parse(r.MCPURL); err != nil || (u.Scheme != "http" && u.Scheme != "https") || u.Host == "" {
				add(p+".mcp_url", "must be an http or https URL")
			}
		} else if r.MCPURL != "" {
			add(p+".mcp_url", "only an mcp_server resource has an mcp_url")
		}
		r.compiledInputs = map[string]*jsonschema.Schema{}
		r.compiledEvents = map[string]*jsonschema.Schema{}
		for _, name := range sortedKeys(r.Commands) {
			c := r.Commands[name]
			cp := p + ".commands." + name
			if !namePattern.MatchString(name) {
				add(cp, "command name must match %s", namePattern)
			}
			if len([]rune(c.Description)) > maxDescRunes {
				add(cp+".description", "at most %d characters", maxDescRunes)
			}
			cls := strings.ToLower(strings.TrimSpace(c.Class))
			if cls == "" {
				cls = "final"
			}
			if cls != "read_only" && cls != "undoable" && cls != "final" {
				add(cp+".class", "must be read_only, undoable or final")
			}
			c.Class = cls
			preset := c.Delivery
			if preset == "" {
				preset = defaultPreset(cls)
			}
			if _, ok := presetTracking[preset]; !ok {
				add(cp+".delivery", "must be online_only, queue_until_expiry, desired_state or confirmed")
			} else {
				if c.MaxQueueS != nil && (*c.MaxQueueS < 0 || *c.MaxQueueS > 86400 || (preset == "online_only" && *c.MaxQueueS != 0)) {
					add(cp+".max_queue_s", "must be 0-86400, and 0 with online_only")
				}
				if c.Tracking != "" && c.Tracking != "journal" && c.Tracking != presetTracking[preset] {
					add(cp+".tracking", "may only be made stricter (journal)")
				}
				if c.Retry != "" && c.Retry != "never" && c.Retry != presetRetry[preset] {
					add(cp+".retry", "may only be made stricter (never)")
				}
			}
			if c.MaxTriggerAgeS != nil && (*c.MaxTriggerAgeS < 1 || *c.MaxTriggerAgeS > 86400) {
				add(cp+".max_trigger_age_s", "must be 1-86400")
			}
			if absent(c.InputSchema) {
				c.InputSchema = json.RawMessage(`{"additionalProperties":false,"type":"object"}`)
			}
			if s, err := checkSchema(c.InputSchema); err != nil {
				add(cp+".input_schema", "%v", err)
			} else {
				r.compiledInputs[name] = s
			}
			r.Commands[name] = c
		}
		for _, name := range sortedKeys(r.Events) {
			e := r.Events[name]
			ep := p + ".events." + name
			if !namePattern.MatchString(name) {
				add(ep, "event name must match %s", namePattern)
			}
			if len([]rune(e.Description)) > maxDescRunes {
				add(ep+".description", "at most %d characters", maxDescRunes)
			}
			if e.Durability != "" && e.Durability != "ram" && e.Durability != "persistent" {
				add(ep+".durability", "must be ram or persistent")
			}
			if e.Fallback != "" && (e.Fallback != "none" && e.Fallback != "ram" || (e.Fallback == "ram" && e.Durability != "persistent")) {
				add(ep+".fallback", "must be none, or ram for a persistent event")
			}
			if e.Overflow != "" && e.Overflow != "drop_oldest" && e.Overflow != "drop_newest" {
				add(ep+".overflow", "must be drop_oldest or drop_newest")
			}
			if e.MaxAgeS != nil && (*e.MaxAgeS < 1 || *e.MaxAgeS > 604800) {
				add(ep+".max_age_s", "must be 1-604800")
			}
			if !absent(e.PayloadSchema) {
				if s, err := checkSchema(e.PayloadSchema); err != nil {
					add(ep+".payload_schema", "%v", err)
				} else {
					r.compiledEvents[name] = s
				}
			}
		}
		if r.StateHistory != "" && r.StateHistory != "off" && r.StateHistory != "ram" && r.StateHistory != "persistent" {
			add(p+".state_history", "must be off, ram or persistent")
		}
		if !absent(r.StateSchema) {
			if s, err := checkSchema(r.StateSchema); err != nil {
				add(p+".state_schema", "%v", err)
			} else {
				r.compiledState = s
			}
		}
	}
	if len(problems) > 0 {
		return nil, problems
	}
	return &doc, nil
}

func (d *document) resource(key string) *resourceDoc {
	for i := range d.Resources {
		if d.Resources[i].Key == key {
			return &d.Resources[i]
		}
	}
	return nil
}

func absent(raw json.RawMessage) bool {
	t := strings.TrimSpace(string(raw))
	return t == "" || t == "null"
}

type refusingLoader struct{}

func (refusingLoader) Load(u string) (any, error) {
	return nil, fmt.Errorf("loading %s is not allowed: a schema may only refer to itself", u)
}

func checkSchema(raw json.RawMessage) (*jsonschema.Schema, error) {
	if len(raw) > maxSchemaBytes {
		return nil, fmt.Errorf("schema is %d bytes; at most %d", len(raw), maxSchemaBytes)
	}
	v, err := jsonschema.UnmarshalJSON(bytes.NewReader(raw))
	if err != nil {
		return nil, fmt.Errorf("not valid JSON: %v", err)
	}
	obj, ok := v.(map[string]any)
	if !ok {
		return nil, errors.New("must be a JSON object")
	}
	if s, ok := obj["$schema"]; ok {
		str, _ := s.(string)
		if strings.TrimRight(str, "#") != draft2020 {
			return nil, fmt.Errorf("$schema must be %s or left out", draft2020)
		}
	}
	if err := checkRefs(v, 0); err != nil {
		return nil, err
	}
	c := jsonschema.NewCompiler()
	c.DefaultDraft(jsonschema.Draft2020)
	c.UseLoader(refusingLoader{})
	if err := c.AddResource("mem://edge/schema.json", v); err != nil {
		return nil, err
	}
	s, err := c.Compile("mem://edge/schema.json")
	if err != nil {
		msg := err.Error()
		if i := strings.IndexByte(msg, '\n'); i >= 0 {
			msg = msg[:i]
		}
		return nil, fmt.Errorf("not a valid JSON Schema: %s", msg)
	}
	return s, nil
}

func checkRefs(v any, depth int) error {
	if depth > 32 {
		return errors.New("schema is nested deeper than 32 levels")
	}
	switch t := v.(type) {
	case map[string]any:
		for k, child := range t {
			switch k {
			case "$ref", "$dynamicRef", "$recursiveRef":
				s, _ := child.(string)
				if !strings.HasPrefix(strings.TrimSpace(s), "#") {
					return fmt.Errorf("%s must refer inside the schema (start with #)", k)
				}
			case "$id":
				if s, _ := child.(string); strings.Contains(s, ":") {
					return errors.New("$id may not be an absolute URI")
				}
			}
			if err := checkRefs(child, depth+1); err != nil {
				return err
			}
		}
	case []any:
		for _, child := range t {
			if err := checkRefs(child, depth+1); err != nil {
				return err
			}
		}
	}
	return nil
}

// validate checks a JSON value against a compiled schema; nil schema accepts anything.
func validate(s *jsonschema.Schema, raw json.RawMessage) error {
	if s == nil {
		return nil
	}
	v, err := jsonschema.UnmarshalJSON(bytes.NewReader(raw))
	if err != nil {
		return err
	}
	if err := s.Validate(v); err != nil {
		msg := err.Error()
		msg = strings.ReplaceAll(msg, "\n", "; ")
		return errors.New(msg)
	}
	return nil
}

// synthesizeArgs builds arguments that should pass a simple input schema: every required property gets a value of
// its type (first enum value, minimum, true, "test", nested objects recursively).
func synthesizeArgs(schema json.RawMessage) json.RawMessage {
	var s map[string]any
	if json.Unmarshal(schema, &s) != nil {
		return json.RawMessage(`{}`)
	}
	b, _ := json.Marshal(synth(s, 0))
	return b
}

func synth(s map[string]any, depth int) any {
	if depth > 8 {
		return nil
	}
	if e, ok := s["enum"].([]any); ok && len(e) > 0 {
		return e[0]
	}
	if c, ok := s["const"]; ok {
		return c
	}
	typ, _ := s["type"].(string)
	if arr, ok := s["type"].([]any); ok && len(arr) > 0 {
		typ, _ = arr[0].(string)
	}
	switch typ {
	case "boolean":
		return true
	case "integer", "number":
		if m, ok := s["minimum"].(float64); ok {
			return m
		}
		return 1
	case "string":
		return "test"
	case "array":
		return []any{}
	case "null":
		return nil
	default:
		out := map[string]any{}
		props, _ := s["properties"].(map[string]any)
		req, _ := s["required"].([]any)
		for _, r := range req {
			name, _ := r.(string)
			if ps, ok := props[name].(map[string]any); ok {
				out[name] = synth(ps, depth+1)
			} else {
				out[name] = true
			}
		}
		return out
	}
}

func sortedKeys[V any](m map[string]V) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}
