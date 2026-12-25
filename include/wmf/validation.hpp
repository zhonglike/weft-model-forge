#pragma once
#include "wmf/types.hpp"
#include <string>
#include <vector>

namespace wmf {

// Severity tiers (P1-C3): BLOCKER fails the gate; WARNING passes with
// warnings; INFO is recorded only.
enum class Severity { Blocker, Warning, Info };

struct Finding {
  std::string rule_id;
  Severity severity = Severity::Info;
  std::string location;       // e.g. "mesh[0].face[12]" / "mesh[0].edge(3,7)"
  std::string message;
  std::string knowledge_ref;  // knowledge base entry id (HF-02 traceability)
  std::string fix_suggestion;
};

struct ValidationReport {
  std::vector<Finding> findings;
  std::string knowledge_version = kKnowledgeVersion;
  std::string validation_rules_version = kValidationRulesVersion;
  // Rule coverage summary (WFM P1-C1~C3 verdict §B): a PASS means only that
  // the applicable implemented rules that actually ran passed. Deferred
  // rules are never reported as passed.
  std::vector<std::string> implemented_rules;
  std::vector<std::string> deferred_rules;
  std::vector<std::string> executed_rules;
  std::vector<std::string> not_applicable_rules;
  size_t blocker_count() const;
  size_t warning_count() const;
  // passed | passed_with_warnings | failed
  std::string status() const;
  bool qualified() const { return blocker_count() == 0; }
  std::string to_json() const;
};

// Rule registry for vrules-1.0.0 (governance: published rule definitions are
// never silently modified; semantic changes bump the rules version and old
// reports stay interpretable). Deferred rules keep their ID and reason.
struct RuleInfo {
  std::string id;
  Severity default_severity;
  bool deferred = false;
  std::string knowledge_ref;
  std::string defer_reason;        // empty when implemented
  std::string future_acceptance;   // empty when implemented
};
const std::vector<RuleInfo>& rule_registry();

// Runs the full rule set: mesh integrity, topology, normals, UV, material,
// skin weights, license. No bypass: export paths must call this (ADR-0003).
ValidationReport validate_project(const Project& p);

// UV metrics helpers (T-05)
double uv_triangle_area(const Mesh& m, size_t face);
size_t count_uv_overlaps(const Mesh& m, size_t pair_cap = 200000);

// Per-mesh UV stretch / texel-density metrics (T-05). area_ratio per face =
// 3D area / UV area; texel density at a 1024px reference texture =
// sqrt(UV area / 3D area) * 1024 texels per world unit. V-UV-03 consumes
// variance_ratio; the metrics are also the texel-density report source.
struct UvMetrics {
  size_t overlap_pairs = 0;
  size_t measured_faces = 0;
  double min_area_ratio = 0;
  double max_area_ratio = 0;
  double mean_area_ratio = 0;
  double variance_ratio = 1.0;  // max/min area ratio (1 = uniform)
  double min_texel_density = 0;
  double max_texel_density = 0;
  double mean_texel_density = 0;
};
UvMetrics uv_metrics(const Mesh& m, double reference_texture_px = 1024.0);

}  // namespace wmf
