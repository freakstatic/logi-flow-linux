# Protobuf Extraction Notes

## Source Binary
- **File**: `logioptionsplus_agent.exe` (63,453,848 bytes, PE32+ x86-64)
- **Location**: `/home/lagosta/.openclaw/workspace/Projects/LogiOptionsLinux/Windows/LogiOptionsPlus/`
- **Section**: Proto descriptors live in `.rdata` (offset 0x02b82c00 - 0x033baa00)

## Extraction Method
1. Scan binary for `0x0a + varint + "logi/...proto"` byte patterns (protobuf field 1 = name)
2. Verify `0x12 + varint + package_name` follows (protobuf field 2 = package)
3. Byte-by-byte scan to find maximum `ParseFromString()` size (grows until parse fails = exact boundary)
4. Re-serialize via `SerializeToString()` to get exact canonical bytes
5. Write `.proto` text files and FileDescriptorSet binary

## Key Insight
Descriptors are **not** stored as a contiguous `FileDescriptorSet` blob. They're scattered individually throughout `.rdata` with non-proto data between them. The boundary between a valid descriptor and the next chunk of data is abrupt — parsing fails the moment you read past the exact end.

Some proto names appear only as dependency references (field 3 = `0x1a`) in other protos, not as field 1 (`0x0a`) of their own descriptor. For those, search for ALL occurrences and try each one.

## Results
- **72 .proto files** extracted to `proto/` directory
- **1,162 messages**, **259 enums** total
- Only `media.proto` is enum-only (no messages)
- Saved as text `.proto` files + binary `tools/protos.bin` (FileDescriptorSet)

## Proto Package Naming
- `logi/protocol/*.proto` → package `logi.protocol.*`
- `logi/common_protocol/*.proto` → package varies:
  - Most use `logi.protocol.*` (e.g. `api.proto` → `logi.protocol.api`)
  - Exception: `installer.proto` → `logi.common_protocol.installer`
  - `message.proto` → `logi.protocol` (base package, contains `Result` message)

## Largest Protos (by message count)
| Proto | Messages | Enums | Notes |
|-------|----------|-------|-------|
| devices.proto | 196 | 50 | All device descriptors, settings, capabilities |
| lps.proto | 114 | 9 | LPS (Low Power State?) protocol |
| profiles_v2.proto | 75 | 9 | User profiles, app rules, smart actions |
| integrations.proto | 64 | 14 | Third-party integrations (O365, Zoom, etc.) |
| macros.proto | 55 | 25 | Macro definitions, key sequences |
| unified_profiles.proto | 40 | 7 | Unified profile system |
| updates.proto | 40 | 13 | Software update protocol |
| flow.proto | 13 | 3 | Flow cross-device switching |
| haptics.proto | 33 | 6 | Haptic feedback |
| firmware_lighting.proto | 28 | 5 | Firmware-controlled lighting |