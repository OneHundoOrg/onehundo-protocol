pub mod deflate;
pub mod json;
pub mod validators;
pub mod zip_archive;

#[cfg(test)]
mod tests {
    use super::deflate::crc32;
    use super::json::parse_json;
    use super::validators::{
        is_safe_archive_path, is_safe_glob, is_safe_relative_path, is_safe_watch_path_glob,
        validate_manifest, validate_observation_json_str, validate_pack_bytes,
        validate_save_rules_json_str, validate_semantic_jsonl_str, validate_sidecar_bytes,
        validate_pack_bytes_strict, validate_sparse_jsonl_str, MAX_SIDECAR_BYTES,
    };

    /// Minimal stored-entry ZIP builder for deterministic security unit tests.
    fn build_test_zip(entries: &[(&str, &[u8], u32, u16)]) -> Vec<u8> {
        let mut out = Vec::new();
        let mut cd = Vec::new();

        for (name, data, ext_attr, method) in entries {
            let local_off = out.len() as u32;
            let crc = crc32(data);
            let name_bytes = name.as_bytes();
            let comp_len = data.len() as u32;
            let uncomp_len = data.len() as u32;

            // Local file header
            out.extend_from_slice(&0x0403_4b50u32.to_le_bytes());
            out.extend_from_slice(&20u16.to_le_bytes()); // version
            out.extend_from_slice(&0u16.to_le_bytes()); // flags
            out.extend_from_slice(&method.to_le_bytes());
            out.extend_from_slice(&0u16.to_le_bytes()); // mod time
            out.extend_from_slice(&0u16.to_le_bytes()); // mod date
            out.extend_from_slice(&crc.to_le_bytes());
            out.extend_from_slice(&comp_len.to_le_bytes());
            out.extend_from_slice(&uncomp_len.to_le_bytes());
            out.extend_from_slice(&(name_bytes.len() as u16).to_le_bytes());
            out.extend_from_slice(&0u16.to_le_bytes()); // extra len
            out.extend_from_slice(name_bytes);
            out.extend_from_slice(data);

            // Central directory header
            cd.extend_from_slice(&0x0201_4b50u32.to_le_bytes());
            cd.extend_from_slice(&((3u16 << 8) | 20u16).to_le_bytes()); // Unix
            cd.extend_from_slice(&20u16.to_le_bytes());
            cd.extend_from_slice(&0u16.to_le_bytes());
            cd.extend_from_slice(&method.to_le_bytes());
            cd.extend_from_slice(&0u16.to_le_bytes());
            cd.extend_from_slice(&0u16.to_le_bytes());
            cd.extend_from_slice(&crc.to_le_bytes());
            cd.extend_from_slice(&comp_len.to_le_bytes());
            cd.extend_from_slice(&uncomp_len.to_le_bytes());
            cd.extend_from_slice(&(name_bytes.len() as u16).to_le_bytes());
            cd.extend_from_slice(&0u16.to_le_bytes());
            cd.extend_from_slice(&0u16.to_le_bytes());
            cd.extend_from_slice(&0u16.to_le_bytes());
            cd.extend_from_slice(&0u16.to_le_bytes());
            cd.extend_from_slice(&ext_attr.to_le_bytes());
            cd.extend_from_slice(&local_off.to_le_bytes());
            cd.extend_from_slice(name_bytes);
        }

        let cd_off = out.len() as u32;
        let cd_sz = cd.len() as u32;
        out.extend_from_slice(&cd);

        // End of central directory
        out.extend_from_slice(&0x0605_4b50u32.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        out.extend_from_slice(&(entries.len() as u16).to_le_bytes());
        out.extend_from_slice(&(entries.len() as u16).to_le_bytes());
        out.extend_from_slice(&cd_sz.to_le_bytes());
        out.extend_from_slice(&cd_off.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        out
    }

    const VALID_MANIFEST: &str = r#"{
        "manifest_version": "0.1.0",
        "pack_id": "sony.bloodborne.core",
        "canonical_game_id": "sony.bloodborne",
        "title": "Bloodborne (PC Port)",
        "matchers": [{"matcher_type": "build_id", "value": "bbport-0.9.1"}],
        "profiles": {"semantic": {"enabled": true, "producer_ids": ["bbport_pc"]}},
        "achievements": [{
            "canonical_achievement_id": "ach_cleric_beast",
            "title": "Cleric Beast",
            "description": "Defeat Cleric Beast.",
            "points": 15,
            "supported_modes": ["STANDARD", "ENCORE"],
            "minimum_trust_tier": "VERIFIED_INTEGRATION"
        }]
    }"#;

    #[test]
    fn accepts_valid_pack() {
        let zip = build_test_zip(&[("manifest.json", VALID_MANIFEST.as_bytes(), 0o100644 << 16, 0)]);
        assert_eq!(validate_pack_bytes(&zip).unwrap(), 1);
    }

    #[test]
    fn accepts_declarative_save_rules_and_multi_matchers() {
        let manifest = r#"{
            "manifest_version": "0.1.0",
            "pack_id": "nintendo.oot.multi",
            "canonical_game_id": "nintendo.oot",
            "title": "The Legend of Zelda: Ocarina of Time",
            "matchers": [
                {"matcher_type": "executable", "value": "soh.exe", "os": "windows", "launcher": "playnite"},
                {"matcher_type": "app_id", "value": "longshot-recomp", "os": "linux", "launcher": "recomp"},
                {"matcher_type": "save_path_glob", "value": "**/progress.sav", "os": "steamos"}
            ],
            "profiles": {
                "observation": {
                    "enabled": true,
                    "sources": [{"source_type": "save_file", "evidence_class": "LOCALLY_OBSERVED", "file_glob": "**/progress.sav"}],
                    "rules_file": "rules/save.json",
                    "watch_paths": [{"os": "linux", "launcher": "soh", "path_glob": "$HOME/.local/share/soh/*"}]
                }
            },
            "achievements": [{
                "canonical_achievement_id": "ach_deku_tree",
                "title": "Inside the Deku Tree",
                "description": "Obtain the Kokiri Emerald.",
                "points": 15,
                "supported_modes": ["STANDARD", "ENCORE"],
                "minimum_trust_tier": "LOCAL"
            }]
        }"#;
        let save_rules = r#"{
            "schema_version": "0.1.0",
            "canonical_game_id": "nintendo.oot",
            "watchers": [{
                "id": "oot_json",
                "source_type": "save_file",
                "format": "json",
                "file_glob": "**/save/*.json",
                "max_file_size_bytes": 1048576,
                "achievement_rules": [{
                    "achievement_id": "ach_deku_tree",
                    "conditions": [{
                        "path": "quest.kokiri_emerald",
                        "value_type": "bool",
                        "op": "==",
                        "value": true
                    }]
                }]
            }]
        }"#;
        let zip = build_test_zip(&[
            ("manifest.json", manifest.as_bytes(), 0o100644 << 16, 0),
            ("rules/save.json", save_rules.as_bytes(), 0o100644 << 16, 0),
        ]);
        assert_eq!(validate_pack_bytes(&zip).unwrap(), 2);
    }

    #[test]
    fn rejects_unsafe_save_rules_or_mismatched_game_id() {
        let bad_glob = r#"{
            "schema_version": "0.1.0",
            "canonical_game_id": "nintendo.oot",
            "watchers": [{
                "id": "bad",
                "source_type": "save_file",
                "format": "binary",
                "file_glob": "../outside.sav",
                "achievement_rules": [{
                    "achievement_id": "ach_one",
                    "conditions": [{"offset": 0, "value_type": "u8", "op": "nonzero"}]
                }]
            }]
        }"#;
        assert!(validate_save_rules_json_str(bad_glob, "nintendo.oot")
            .unwrap_err()
            .contains("unsafe file_glob"));
        assert!(validate_save_rules_json_str(bad_glob, "other.game")
            .unwrap_err()
            .contains("does not match manifest"));
        assert!(!is_safe_watch_path_glob("$HOME/../etc/passwd"));
        assert!(is_safe_watch_path_glob("$HOME/.local/share/shadPS4/*"));
    }

    #[test]
    fn rejects_zip_slip_traversal() {
        let zip = build_test_zip(&[
            ("manifest.json", VALID_MANIFEST.as_bytes(), 0o100644 << 16, 0),
            ("../evil.json", b"{}", 0o100644 << 16, 0),
        ]);
        let err = validate_pack_bytes(&zip).unwrap_err();
        assert!(err.contains("traversal"), "unexpected err: {}", err);
    }

    #[test]
    fn rejects_symlink_entry() {
        let zip = build_test_zip(&[
            ("manifest.json", VALID_MANIFEST.as_bytes(), 0o100644 << 16, 0),
            ("assets/link.json", b"/etc/passwd", 0o120777 << 16, 0),
        ]);
        let err = validate_pack_bytes(&zip).unwrap_err();
        assert!(err.contains("symbolic link"), "unexpected err: {}", err);
    }

    #[test]
    fn rejects_duplicate_entry_names() {
        let zip = build_test_zip(&[
            ("manifest.json", VALID_MANIFEST.as_bytes(), 0o100644 << 16, 0),
            ("rules/save.json", b"{}", 0o100644 << 16, 0),
            ("rules/save.json", b"[]", 0o100644 << 16, 0),
        ]);
        let err = validate_pack_bytes(&zip).unwrap_err();
        assert!(err.contains("duplicate"), "unexpected err: {}", err);
    }

    #[test]
    fn rejects_disallowed_executable_extension() {
        let zip = build_test_zip(&[
            ("manifest.json", VALID_MANIFEST.as_bytes(), 0o100644 << 16, 0),
            ("payload.sh", b"#!/bin/sh", 0o100755 << 16, 0),
        ]);
        let err = validate_pack_bytes(&zip).unwrap_err();
        assert!(err.contains("disallowed file extension"), "unexpected err: {}", err);
    }

    #[test]
    fn rejects_plane_c_claiming_direct_integration() {
        let bad_obs = r#"{
            "schema_version": "0.1.0",
            "observation_id": "550e8400-e29b-41d4-a716-446655440001",
            "canonical_game_id": "shared.steam.game",
            "observer_id": "steam_save_scanner",
            "source_type": "save_file",
            "observed_at": "2026-11-24T12:00:00Z",
            "record_kind": "ACHIEVEMENT_EVIDENCE",
            "key": "ach_first_clear",
            "progression_mode": "STANDARD",
            "trust_tier": "LOCAL",
            "evidence_class": "DIRECT_INTEGRATION_EVENT",
            "verification_state": "UNVERIFIED"
        }"#;
        let err = validate_observation_json_str(bad_obs).unwrap_err();
        assert!(err.contains("evidence_class"), "unexpected err: {}", err);
    }

    #[test]
    fn rejects_non_monotonic_semantic_sequence() {
        let bad_events = concat!(
            r#"{"schema_version":"0.1.0","canonical_game_id":"sony.bloodborne","producer_id":"bbport","session_id":"550e8400-e29b-41d4-a716-446655440000","sequence_number":2,"idempotency_key":"bbport:550e8400-e29b-41d4-a716-446655440000:2","timestamp_nanos":200,"event_type":"STAT_INC","key":"kills","int_value":1,"progression_mode":"STANDARD","trust_tier":"LOCAL","evidence_class":"DIRECT_INTEGRATION_EVENT","verification_state":"PENDING"}"#,
            "\n",
            r#"{"schema_version":"0.1.0","canonical_game_id":"sony.bloodborne","producer_id":"bbport","session_id":"550e8400-e29b-41d4-a716-446655440000","sequence_number":1,"idempotency_key":"bbport:550e8400-e29b-41d4-a716-446655440000:1","timestamp_nanos":100,"event_type":"STAT_INC","key":"kills","int_value":1,"progression_mode":"STANDARD","trust_tier":"LOCAL","evidence_class":"DIRECT_INTEGRATION_EVENT","verification_state":"PENDING"}"#,
            "\n"
        );
        let err = validate_semantic_jsonl_str(bad_events).unwrap_err();
        assert!(err.contains("non-monotonic"), "unexpected err: {}", err);
    }

    #[test]
    fn rejects_frame_gap_without_count() {
        let bad_sparse = r#"{"schema_version":"0.1.0","canonical_game_id":"shared.emu.game","producer_id":"emu_a","session_id":"550e8400-e29b-41d4-a716-446655440002","slot_index":0,"slot_state":"READY","sequence_number":1,"timestamp_nanos":16666667,"lifecycle_signal":"FRAME_GAP","frame_gap_count":0,"payload_size_bytes":16,"progression_mode":"STANDARD","trust_tier":"LOCAL","evidence_class":"RUNTIME_OBSERVED","verification_state":"PENDING"}"#;
        let err = validate_sparse_jsonl_str(bad_sparse).unwrap_err();
        assert!(err.contains("frame_gap_count"), "unexpected err: {}", err);
    }

    #[test]
    fn accepts_cheat_toggle_lifecycle_signal() {
        let sparse = r#"{"schema_version":"0.1.0","canonical_game_id":"shared.emu.game","producer_id":"emu_a","session_id":"550e8400-e29b-41d4-a716-446655440002","slot_index":0,"slot_state":"READY","sequence_number":1,"timestamp_nanos":16666667,"lifecycle_signal":"CHEAT_TOGGLE","frame_gap_count":0,"payload_size_bytes":16,"progression_mode":"STANDARD","trust_tier":"LOCAL","evidence_class":"RUNTIME_OBSERVED","verification_state":"PENDING"}"#;
        assert_eq!(validate_sparse_jsonl_str(sparse), Ok(1));
        let unknown = sparse.replace("CHEAT_TOGGLE", "GOD_MODE");
        assert!(validate_sparse_jsonl_str(&unknown).unwrap_err().contains("lifecycle_signal"));
    }

    fn manifest_with(patch: &str, value: &str) -> String {
        VALID_MANIFEST.replacen(patch, value, 1)
    }

    fn manifest_err(json: &str) -> String {
        validate_manifest(&parse_json(json).expect("test manifest parses"), None).unwrap_err()
    }

    fn observation(trust: &str, evidence: &str, verification: &str) -> String {
        format!(
            r#"{{"schema_version":"0.1.0","observation_id":"550e8400-e29b-41d4-a716-446655440009","canonical_game_id":"shared.steam.game","observer_id":"scanner","source_type":"save_file","observed_at":"2026-11-27T12:00:00Z","record_kind":"ACHIEVEMENT_EVIDENCE","key":"ach_one","progression_mode":"STANDARD","trust_tier":"{}","evidence_class":"{}","verification_state":"{}"}}"#,
            trust, evidence, verification
        )
    }

    #[test]
    fn archive_paths_reject_traversal_and_empty_segments() {
        for ok in ["assets/icon.png", "assets/a/b-c_d.v2.webp", "assets/x.JPG"] {
            assert!(is_safe_archive_path(ok, "assets", &["png", "jpg", "webp"]), "{}", ok);
        }
        for bad in [
            "assets/../secret.png",
            "assets/./icon.png",
            "assets//icon.png",
            "assets/a/../../x.png",
            "assets/.hidden.png",
            "/assets/icon.png",
            "assets/icon.svg",
            "assetsx/icon.png",
        ] {
            assert!(!is_safe_archive_path(bad, "assets", &["png", "jpg", "webp"]), "{}", bad);
        }
        assert!(is_safe_archive_path("rules/eval/main.wasm", "rules", &["wasm"]));
        assert!(!is_safe_archive_path("rules/../main.wasm", "rules", &["wasm"]));
        assert!(is_safe_relative_path("achievements/default.json"));
        assert!(!is_safe_relative_path("../default.json"));
        assert!(!is_safe_relative_path("/etc/passwd"));
        assert!(is_safe_glob("**/progress.sav"));
        for bad in ["../**/*.sav", "/home/*/x", "C:/Saves/*", "saves\\*.sav", "a/../../b"] {
            assert!(!is_safe_glob(bad), "{}", bad);
        }
    }

    #[test]
    fn manifest_rejects_traversal_icon_and_module_paths() {
        let icon = manifest_with(r#""points": 15,"#, r#""points": 15, "icon_path": "assets/../../x.png","#);
        assert!(manifest_err(&icon).contains("icon_path"));
        let wasm = manifest_with(
            r#""title": "Bloodborne (PC Port)","#,
            r#""title": "Bloodborne (PC Port)", "wasm_sandbox": {"module_path": "rules/../x.wasm", "sha256": "aa", "max_memory_bytes": 65536, "max_fuel_per_frame": 1000},"#,
        );
        assert!(manifest_err(&wasm).contains("module_path"));
        let rules = manifest_with(r#""producer_ids": ["bbport_pc"]"#, r#""producer_ids": ["bbport_pc"], "rules_file": "../rules.json""#);
        assert!(manifest_err(&rules).contains("rules_file"));
    }

    #[test]
    fn manifest_enforces_max_items_and_lengths() {
        let ids: Vec<String> = (0..33).map(|i| format!("\"p{}\"", i)).collect();
        let many = manifest_with(r#""producer_ids": ["bbport_pc"]"#, &format!(r#""producer_ids": [{}]"#, ids.join(",")));
        assert!(manifest_err(&many).contains("maxItems"));
        let long = manifest_with(r#""producer_ids": ["bbport_pc"]"#, &format!(r#""producer_ids": ["{}"]"#, "p".repeat(129)));
        assert!(manifest_err(&long).contains("maxLength"));
        let dup = manifest_with(r#""supported_modes": ["STANDARD", "ENCORE"]"#, r#""supported_modes": ["STANDARD", "STANDARD"]"#);
        assert!(manifest_err(&dup).contains("duplicate"));
        let authors: Vec<String> = (0..33).map(|i| format!("\"a{}\"", i)).collect();
        let crowd = manifest_with(r#""title": "Bloodborne (PC Port)","#, &format!(r#""title": "Bloodborne (PC Port)", "authors": [{}],"#, authors.join(",")));
        assert!(manifest_err(&crowd).contains("maxItems"));
    }

    fn signed_manifest(signature: &str) -> String {
        manifest_with(
            r#""title": "Bloodborne (PC Port)","#,
            &format!(r#""title": "Bloodborne (PC Port)", "signature": {},"#, signature),
        )
    }

    fn signature_block(alg: &str, canon: &str, key: &str, sig: &str) -> String {
        format!(
            r#"{{"alg": "{}", "key_id": "onehundo-test-1", "signer_public_key": "{}", "canonicalization": "{}", "signed_at": "2026-11-29T00:00:00Z", "sig": "{}"}}"#,
            alg, key, canon, sig
        )
    }

    #[test]
    fn manifest_signature_block_is_structurally_checked() {
        let key = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";
        let sig = "ab".repeat(64);
        let ok = signed_manifest(&signature_block("ed25519", "rfc8785-jcs", key, &sig));
        validate_manifest(&parse_json(&ok).unwrap(), None).expect("well-formed signature block");

        let cases = [
            (signature_block("rsa", "rfc8785-jcs", key, &sig), "alg"),
            (signature_block("ed25519", "none", key, &sig), "canonicalization"),
            (signature_block("ed25519", "rfc8785-jcs", &key[..62], &sig), "signer_public_key"),
            (signature_block("ed25519", "rfc8785-jcs", &key.to_uppercase(), &sig), "signer_public_key"),
            (signature_block("ed25519", "rfc8785-jcs", key, &sig[..126]), "sig"),
            (signature_block("ed25519", "rfc8785-jcs", key, &"zz".repeat(64)), "sig"),
        ];
        for (block, needle) in cases {
            let err = manifest_err(&signed_manifest(&block));
            assert!(err.contains(needle), "{} -> {}", needle, err);
        }
        let legacy = signed_manifest(r#"{"algorithm": "ed25519", "key_id": "k", "signature_base64": "AAAAAAAAAAAAAAAAAAAA", "signed_at": "2026-11-29T00:00:00Z"}"#);
        assert!(manifest_err(&legacy).contains("unknown field"));
    }

    #[test]
    fn plane_c_records_are_only_self_reported() {
        let base = observation("LOCAL", "LOCALLY_OBSERVED", "UNVERIFIED");
        let ok = base.replacen("\"verification_state\"", "\"trust_classification\":\"SELF_REPORTED\",\"verification_state\"", 1);
        validate_observation_json_str(&ok).expect("SELF_REPORTED Plane C record");
        let bad = base.replacen("\"verification_state\"", "\"trust_classification\":\"TRUSTED\",\"verification_state\"", 1);
        let err = validate_observation_json_str(&bad).unwrap_err();
        assert!(err.contains("trust_classification"), "{}", err);
    }

    #[test]
    fn manifest_accepts_and_validates_oap_mapping_fields() {
        let ok = manifest_with(
            r#""canonical_game_id": "sony.bloodborne","#,
            r#""canonical_game_id": "sony.bloodborne", "oap_edition_id": "steam.bbport.pc","#,
        )
        .replacen(
            r#""canonical_achievement_id": "ach_cleric_beast","#,
            r#""canonical_achievement_id": "ach_cleric_beast", "oap_achievement_id": "ACH_CLERIC_BEAST","#,
            1,
        );
        validate_manifest(&parse_json(&ok).unwrap(), None).expect("valid oap mapping fields");

        let bad_ed = manifest_with(
            r#""canonical_game_id": "sony.bloodborne","#,
            r#""canonical_game_id": "sony.bloodborne", "oap_edition_id": "Bad..Edition","#,
        );
        assert!(manifest_err(&bad_ed).contains("oap_edition_id"));

        let bad_ach = manifest_with(
            r#""canonical_achievement_id": "ach_cleric_beast","#,
            r#""canonical_achievement_id": "ach_cleric_beast", "oap_achievement_id": "has space","#,
        );
        assert!(manifest_err(&bad_ach).contains("oap_achievement_id"));
    }

    #[test]
    fn plane_c_records_cannot_claim_verified_integration_or_competitive() {
        assert_eq!(validate_observation_json_str(&observation("LOCAL", "LOCALLY_OBSERVED", "UNVERIFIED")).unwrap(), 1);
        assert_eq!(validate_observation_json_str(&observation("LOCAL", "PLATFORM_CONFIRMED", "VERIFIED")).unwrap(), 1);
        for tier in ["VERIFIED_INTEGRATION", "COMPETITIVE"] {
            let err = validate_observation_json_str(&observation(tier, "PLATFORM_CONFIRMED", "UNVERIFIED")).unwrap_err();
            assert!(err.contains("trust_tier"), "{}: {}", tier, err);
        }
        for evidence in ["LOCALLY_OBSERVED", "INFERRED"] {
            let err = validate_observation_json_str(&observation("LOCAL", evidence, "VERIFIED")).unwrap_err();
            assert!(err.contains("PLATFORM_CONFIRMED"), "{}: {}", evidence, err);
        }
    }

    #[test]
    fn accepts_valid_sidecars() {
        let full = br#"{"schema_version":1,"launcher":"decomp-buddy","recomp_game_id":"banjorecomp",
            "canonical_game_id":"rare.banjo_kazooie","executable":"BanjoRecompiled","save_dir":"saves/slot_1"}"#;
        assert_eq!(validate_sidecar_bytes(full).unwrap(), "banjorecomp");
        let canonical_only = br#"{"schema_version":1,"canonical_game_id":"rare.banjo_kazooie","save_dir":"/home/p/.local/share/BK"}"#;
        assert_eq!(validate_sidecar_bytes(canonical_only).unwrap(), "rare.banjo_kazooie");
        // `..` inside a name is not a traversal segment.
        assert!(validate_sidecar_bytes(br#"{"schema_version":1,"recomp_game_id":"x","save_dir":"saves..old"}"#).is_ok());
    }

    #[test]
    fn rejects_bad_schema_version() {
        for body in [
            r#"{"schema_version":2,"recomp_game_id":"banjorecomp"}"#,
            r#"{"schema_version":"1","recomp_game_id":"banjorecomp"}"#,
            r#"{"schema_version":1.0,"recomp_game_id":"banjorecomp"}"#,
            r#"{"recomp_game_id":"banjorecomp"}"#,
        ] {
            assert!(validate_sidecar_bytes(body.as_bytes()).is_err(), "accepted {}", body);
        }
    }

    #[test]
    fn rejects_save_dir_traversal_and_nul() {
        // JSON-escaped values: `\\` is one backslash, `\u0000` a NUL byte.
        for dir in ["..", "../saves", "saves/../../etc", r"saves\\..\\x", r"C:\\Games\\..\\x", r"saves\u0000x"] {
            let body = format!(r#"{{"schema_version":1,"recomp_game_id":"banjorecomp","save_dir":"{}"}}"#, dir);
            let err = validate_sidecar_bytes(body.as_bytes()).expect_err(dir);
            assert!(err.contains("save_dir"), "{} rejected for another reason: {}", dir, err);
        }
    }

    #[test]
    fn rejects_oversized_and_malformed_sidecars() {
        let mut big = br#"{"schema_version":1,"recomp_game_id":"banjorecomp","launcher":"x"}"#.to_vec();
        big.resize(MAX_SIDECAR_BYTES + 1, b' ');
        assert!(validate_sidecar_bytes(&big).unwrap_err().contains("exceeds"));
        let mut at_limit = br#"{"schema_version":1,"recomp_game_id":"banjorecomp"}"#.to_vec();
        at_limit.resize(MAX_SIDECAR_BYTES, b' ');
        assert!(validate_sidecar_bytes(&at_limit).is_ok(), "exactly 64 KiB is allowed");

        for body in [
            r#"{"schema_version":1,"launcher":"quiver"}"#,
            r#"{"schema_version":1,"recomp_game_id":"x","extra":true}"#,
            r#"{"schema_version":1,"canonical_game_id":"Rare.Banjo"}"#,
            r#"{"schema_version":1,"recomp_game_id":""}"#,
            r#"[{"schema_version":1,"recomp_game_id":"x"}]"#,
        ] {
            assert!(validate_sidecar_bytes(body.as_bytes()).is_err(), "accepted {}", body);
        }
        let long_launcher = format!(r#"{{"schema_version":1,"recomp_game_id":"x","launcher":"{}"}}"#, "a".repeat(65));
        assert!(validate_sidecar_bytes(long_launcher.as_bytes()).is_err());
    }

    const FILE: u32 = 0o100644 << 16;

    /// A save-backed pack shaped like the shipped `sm64.recomp` / `oot.forks` packs.
    fn real_save_manifest(achievements: &str) -> String {
        format!(
            r#"{{
            "manifest_version": "0.1.0",
            "pack_id": "test.strict.pack",
            "canonical_game_id": "test.strict",
            "title": "Strict Test",
            "matchers": [{{"matcher_type": "save_path_glob", "value": "**/save.json"}}],
            "profiles": {{"observation": {{
                "enabled": true,
                "sources": [{{"source_type": "save_file", "evidence_class": "LOCALLY_OBSERVED", "file_glob": "**/save.json"}}],"rules_file": "rules/save.json"
            }}}},
            "achievements": [{}]
        }}"#,
            achievements
        )
    }

    fn ach(id: &str, title: &str, description: &str) -> String {
        format!(
            r#"{{"canonical_achievement_id": "{}", "title": "{}", "description": "{}", "points": 10,
                "supported_modes": ["STANDARD"], "minimum_trust_tier": "LOCAL"}}"#,
            id, title, description
        )
    }

    fn save_rules(watcher: &str) -> String {
        format!(
            r#"{{"schema_version": "0.1.0", "canonical_game_id": "test.strict", "watchers": [{}]}}"#,
            watcher
        )
    }

    const REAL_WATCHER: &str = r#"{"id": "main", "source_type": "save_file", "format": "json", "file_glob": "**/save.json",
        "achievement_rules": [{"achievement_id": "ach_one", "conditions": [{"path": "flags.one", "value_type": "bool", "op": "==", "value": true}]}]}"#;
    const TEMPLATE_WATCHER: &str = r#"{"id": "tmpl", "source_type": "save_file", "format": "template", "file_glob": "**/save.json",
        "placeholder_template": true}"#;

    fn strict(manifest: &str, extra: &[(&str, &str)]) -> Result<usize, String> {
        let mut entries: Vec<(&str, &[u8], u32, u16)> = vec![("manifest.json", manifest.as_bytes(), FILE, 0)];
        entries.extend(extra.iter().map(|(n, d)| (*n, d.as_bytes(), FILE, 0)));
        let zip = build_test_zip(&entries);
        validate_pack_bytes(&zip).expect("default mode accepts every strict test pack");
        validate_pack_bytes_strict(&zip)
    }

    #[test]
    fn strict_passes_real_packs() {
        let rules = save_rules(REAL_WATCHER);
        let two = format!("{},{}", ach("ach_one", "Inside the Deku Tree", "Obtain the Kokiri Emerald."), ach("ach_two", "Dodongo's Cavern", "Obtain the Goron Ruby."));
        assert_eq!(strict(&real_save_manifest(&two), &[("rules/save.json", &rules)]).unwrap(), 2);
        // A real watcher alongside a template one (as in `nintendo.oot.forks`) is backed.
        let mixed = save_rules(&format!("{},{}", REAL_WATCHER, TEMPLATE_WATCHER));
        assert!(strict(&real_save_manifest(&two), &[("rules/save.json", &mixed)]).is_ok());
        // Plane B packs with a semantic profile only, like bbport, have nothing more to check.
        assert!(strict(VALID_MANIFEST, &[]).is_ok());
        // "Toadstool" and "Stubborn" are words, not `todo` / `stub` markers.
        let words = real_save_manifest(&ach("ach_one", "Toadstool Hunter", "Find every Toadstool."));
        assert!(strict(&words, &[("rules/save.json", &rules)]).is_ok());
    }

    #[test]
    fn strict_rejects_placeholder_achievement_text() {
        let rules = save_rules(REAL_WATCHER);
        for (title, description, needle) in [
            ("The Old Hunters DLC (slot 1)", "Provisional slot pending OAP Old Hunters DLC trophy 34 reconciliation.", "provisional slot"),
            ("The Old Hunters DLC (legacy id d01)", "Defeat the boss.", "legacy id"),
            ("Boss", "Pending OAP mapping.", "pending oap"),
            ("TODO", "Defeat the boss.", "todo"),
            ("Boss", "Reward: TBD.", "tbd"),
            ("Placeholder achievement", "Defeat the boss.", "placeholder"),
        ] {
            let m = real_save_manifest(&ach("ach_one", title, description));
            let err = strict(&m, &[("rules/save.json", &rules)]).unwrap_err();
            assert!(err.contains(needle) && err.contains("ach_one"), "{} -> {}", needle, err);
        }
    }

    #[test]
    fn strict_rejects_duplicate_titles() {
        let rules = save_rules(REAL_WATCHER);
        let dup = format!("{},{}", ach("ach_one", "Boss Down", "Defeat the first boss."), ach("ach_two", " boss down ", "Defeat the second boss."));
        let err = strict(&real_save_manifest(&dup), &[("rules/save.json", &rules)]).unwrap_err();
        assert!(err.contains("duplicate title") && err.contains("ach_two") && err.contains("ach_one"), "{}", err);
    }

    #[test]
    fn strict_rejects_unbacked_observation_profile() {
        let m = real_save_manifest(&ach("ach_one", "Boss Down", "Defeat the boss."));
        // Template-only rules (the 0.1.x starter packs) and a missing rules_file are both unbacked.
        let tmpl = save_rules(TEMPLATE_WATCHER);
        let err = strict(&m, &[("rules/save.json", &tmpl)]).unwrap_err();
        assert!(err.contains("profiles.observation"), "{}", err);
        let no_rules = m.replacen(r#","rules_file": "rules/save.json""#, "", 1);
        assert_ne!(no_rules, m);
        assert!(strict(&no_rules, &[]).unwrap_err().contains("profiles.observation"));
        // A non-template watcher with no rules backs nothing either.
        let empty = save_rules(r#"{"id": "bare", "source_type": "save_file", "format": "json", "file_glob": "**/save.json"}"#);
        assert!(strict(&m, &[("rules/save.json", &empty)]).unwrap_err().contains("profiles.observation"));
    }

    #[test]
    fn strict_accepts_built_in_native_importers() {
        let m = real_save_manifest(&ach("ach_one", "Boss Down", "Defeat the boss."));
        let no_rules = m.replacen(r#","rules_file": "rules/save.json""#, "", 1);
        // Longshot's progress.sav importer is keyed by game.
        let longshot = no_rules.replace("\"test.strict\"", "\"nintendo.oot.longshot.pc\"");
        assert!(strict(&longshot, &[]).is_ok());
        // Goldberg (`steam_api`) and TrophyDir (`psn_trophy`) are keyed by source type.
        for source in ["steam_api", "psn_trophy"] {
            let native = no_rules.replacen(r#""source_type": "save_file""#, &format!(r#""source_type": "{}""#, source), 1);
            assert!(strict(&native, &[]).is_ok(), "{}", source);
        }
        // A save_file source next to a native one still needs its rules.
        let mixed = no_rules.replacen(
            r#""sources": [{"#,
            r#""sources": [{"source_type": "steam_api", "evidence_class": "LOCALLY_OBSERVED"}, {"#,
            1,
        );
        assert!(strict(&mixed, &[]).unwrap_err().contains("profiles.observation"));
    }

    #[test]
    fn strict_rejects_memory_profile_without_rules() {
        let memory_manifest = |rules_file: &str| {
            VALID_MANIFEST.replacen(
                r#""profiles": {"semantic": {"enabled": true, "producer_ids": ["bbport_pc"]}}"#,
                &format!(
                    r#""profiles": {{"memory": {{"enabled": true, "architecture": "snes", "regions": [{{"region_name": "WRAM", "guest_base_address": "0x7e0000", "size_bytes": 512}}]{}}}}}"#,
                    rules_file
                ),
                1,
            )
        };
        let with_rules = memory_manifest(r#", "rules_file": "rules/memory.json""#);
        let one = r#"{"memory_rules": [{"achievement_id": "ach_cleric_beast", "conditions": [{"region_id": 0, "address": "0x10", "size": "u8", "op": "==", "value": 1}]}]}"#;
        assert!(strict(&with_rules, &[("rules/memory.json", one)]).is_ok());
        for (label, manifest, extra) in [
            ("no rules_file", memory_manifest(""), vec![]),
            ("empty memory_rules", with_rules.clone(), vec![("rules/memory.json", r#"{"memory_rules": []}"#)]),
            ("missing file", with_rules.clone(), vec![]),
            ("stats only", with_rules.clone(), vec![("rules/memory.json", r#"{"memory_stats": [{"stat_key": "x"}]}"#)]),
        ] {
            let err = strict(&manifest, &extra).expect_err(label);
            assert!(err.contains("profiles.memory"), "{}: {}", label, err);
        }
    }
}
