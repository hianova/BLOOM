#import <Foundation/Foundation.h>
#include "bloom.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

struct A2UiBoundVal {
    bool has_literal_str = false;
    std::string literal_str;
    bool has_literal_num = false;
    double literal_num = 0.0;
    bool has_literal_bool = false;
    bool literal_bool = false;
    std::string path;
};

struct A2UiActionCtxItem {
    std::string key;
    A2UiBoundVal val;
};

struct A2UiAction {
    std::string name;
    std::vector<A2UiActionCtxItem> context;
};

struct A2UiComponent {
    std::string id;
    std::string kind; // Catalog component type
    std::vector<std::string> children;
    A2UiBoundVal text;
    A2UiBoundVal label;
    A2UiBoundVal value;
    std::string usage_hint;
    bool primary = false;
    A2UiAction action;
};

struct A2UiSurface {
    std::string surface_id;
    std::string root_id;
    bool rendering_begun = false;
    std::unordered_map<std::string, A2UiComponent> components;
    std::map<std::string, std::string> data_str;
    std::map<std::string, double> data_num;
    std::map<std::string, bool> data_bool;
};

struct A2UiRuntime {
    std::unordered_map<std::string, A2UiSurface> surfaces;
    uint32_t rejected_catalog_count = 0u;
    uint32_t processed_messages = 0u;
};

static const std::set<std::string> &allowed_catalog() {
    static const std::set<std::string> kCatalog = {
        "Column", "Row", "Card", "Text", "Button", "TextField", "CheckBox", "Progress", "Divider"
    };
    return kCatalog;
}

static std::string to_std_str(id obj) {
    if (!obj || obj == (id)[NSNull null]) return "";
    if ([obj isKindOfClass:[NSString class]]) {
        return std::string([(NSString *)obj UTF8String]);
    }
    return "";
}

static A2UiBoundVal parse_bound_val(id obj) {
    A2UiBoundVal bv{};
    if (![obj isKindOfClass:[NSDictionary class]]) {
        if ([obj isKindOfClass:[NSString class]]) {
            bv.has_literal_str = true;
            bv.literal_str = to_std_str(obj);
        } else if ([obj isKindOfClass:[NSNumber class]]) {
            bv.has_literal_num = true;
            bv.literal_num = [(NSNumber *)obj doubleValue];
        }
        return bv;
    }
    NSDictionary *d = (NSDictionary *)obj;
    if (d[@"literalString"]) {
        bv.has_literal_str = true;
        bv.literal_str = to_std_str(d[@"literalString"]);
    }
    if (d[@"literalNumber"]) {
        bv.has_literal_num = true;
        bv.literal_num = [d[@"literalNumber"] doubleValue];
    }
    if (d[@"literalBoolean"]) {
        bv.has_literal_bool = true;
        bv.literal_bool = [d[@"literalBoolean"] boolValue];
    }
    if (d[@"path"]) {
        bv.path = to_std_str(d[@"path"]);
    }
    return bv;
}

static std::string resolve_str(const A2UiSurface &surf, const A2UiBoundVal &bv, const std::string &fallback = "") {
    if (!bv.path.empty()) {
        auto it = surf.data_str.find(bv.path);
        if (it != surf.data_str.end()) return it->second;
    }
    if (bv.has_literal_str) return bv.literal_str;
    return fallback;
}

static double resolve_num(const A2UiSurface &surf, const A2UiBoundVal &bv, double fallback = 0.0) {
    if (!bv.path.empty()) {
        auto it = surf.data_num.find(bv.path);
        if (it != surf.data_num.end()) return it->second;
    }
    if (bv.has_literal_num) return bv.literal_num;
    return fallback;
}

static std::string join_path(const std::string &base, const std::string &key) {
    if (base.empty() || base == "/") return "/" + key;
    if (base.back() == '/') return base + key;
    return base + "/" + key;
}

static bool ingest_a2ui_message(A2UiRuntime &rt, const std::string &json_line) {
    if (json_line.empty()) return true;
    NSData *data = [NSData dataWithBytes:json_line.data() length:json_line.size()];
    NSError *err = nil;
    id root_obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:&err];
    if (err || ![root_obj isKindOfClass:[NSDictionary class]]) {
        fprintf(stderr, "[A2UI] Invalid JSON line: %s\n", json_line.c_str());
        return false;
    }
    NSDictionary *msg = (NSDictionary *)root_obj;
    rt.processed_messages += 1u;

    /* 1. surfaceUpdate / updateComponents */
    NSDictionary *su = msg[@"surfaceUpdate"] ?: msg[@"updateComponents"];
    if ([su isKindOfClass:[NSDictionary class]]) {
        std::string sid = to_std_str(su[@"surfaceId"]);
        if (sid.empty()) sid = "main";
        A2UiSurface &surf = rt.surfaces[sid];
        surf.surface_id = sid;
        NSArray *comps = su[@"components"];
        if ([comps isKindOfClass:[NSArray class]]) {
            for (id item in comps) {
                if (![item isKindOfClass:[NSDictionary class]]) continue;
                NSDictionary *cd = (NSDictionary *)item;
                std::string cid = to_std_str(cd[@"id"]);
                NSDictionary *comp_map = cd[@"component"];
                if (cid.empty() || ![comp_map isKindOfClass:[NSDictionary class]] || comp_map.count == 0) continue;
                NSString *kind_ns = comp_map.allKeys.firstObject;
                std::string kind = to_std_str(kind_ns);
                if (allowed_catalog().count(kind) == 0u) {
                    rt.rejected_catalog_count += 1u;
                    continue;
                }
                NSDictionary *props = comp_map[kind_ns];
                A2UiComponent comp{};
                comp.id = cid;
                comp.kind = kind;
                if ([props isKindOfClass:[NSDictionary class]]) {
                    id ch_obj = props[@"children"];
                    if ([ch_obj isKindOfClass:[NSDictionary class]] && [ch_obj[@"explicitList"] isKindOfClass:[NSArray class]]) {
                        for (id child_id in ch_obj[@"explicitList"]) {
                            std::string s = to_std_str(child_id);
                            if (!s.empty()) comp.children.push_back(s);
                        }
                    } else if ([ch_obj isKindOfClass:[NSArray class]]) {
                        for (id child_id in ch_obj) {
                            std::string s = to_std_str(child_id);
                            if (!s.empty()) comp.children.push_back(s);
                        }
                    }
                    if (props[@"child"]) {
                        std::string single = to_std_str(props[@"child"]);
                        if (!single.empty()) comp.children.push_back(single);
                    }
                    if (props[@"text"]) comp.text = parse_bound_val(props[@"text"]);
                    if (props[@"label"]) comp.label = parse_bound_val(props[@"label"]);
                    if (props[@"value"]) comp.value = parse_bound_val(props[@"value"]);
                    if (props[@"usageHint"]) comp.usage_hint = to_std_str(props[@"usageHint"]);
                    if (props[@"primary"]) comp.primary = [props[@"primary"] boolValue];
                    NSDictionary *act = props[@"action"];
                    if ([act isKindOfClass:[NSDictionary class]]) {
                        comp.action.name = to_std_str(act[@"name"]);
                        NSArray *ctx_arr = act[@"context"];
                        if ([ctx_arr isKindOfClass:[NSArray class]]) {
                            for (id ci in ctx_arr) {
                                if (![ci isKindOfClass:[NSDictionary class]]) continue;
                                A2UiActionCtxItem item_ctx{};
                                item_ctx.key = to_std_str(ci[@"key"]);
                                item_ctx.val = parse_bound_val(ci[@"value"]);
                                if (!item_ctx.key.empty()) comp.action.context.push_back(item_ctx);
                            }
                        }
                    }
                }
                surf.components[cid] = std::move(comp);
            }
        }
    }

    /* 2. dataModelUpdate / updateDataModel */
    NSDictionary *dm = msg[@"dataModelUpdate"] ?: msg[@"updateDataModel"];
    if ([dm isKindOfClass:[NSDictionary class]]) {
        std::string sid = to_std_str(dm[@"surfaceId"]);
        if (sid.empty()) sid = "main";
        A2UiSurface &surf = rt.surfaces[sid];
        surf.surface_id = sid;
        std::string base_path = to_std_str(dm[@"path"]);
        NSArray *contents = dm[@"contents"];
        if ([contents isKindOfClass:[NSArray class]]) {
            for (id entry in contents) {
                if (![entry isKindOfClass:[NSDictionary class]]) continue;
                NSDictionary *ed = (NSDictionary *)entry;
                std::string k = to_std_str(ed[@"key"]);
                if (k.empty()) continue;
                std::string full_path = join_path(base_path, k);
                if (ed[@"valueString"]) surf.data_str[full_path] = to_std_str(ed[@"valueString"]);
                if (ed[@"valueNumber"]) surf.data_num[full_path] = [ed[@"valueNumber"] doubleValue];
                if (ed[@"valueBoolean"]) surf.data_bool[full_path] = [ed[@"valueBoolean"] boolValue];
            }
        }
    }

    /* 3. beginRendering / createSurface */
    NSDictionary *br = msg[@"beginRendering"] ?: msg[@"createSurface"];
    if ([br isKindOfClass:[NSDictionary class]]) {
        std::string sid = to_std_str(br[@"surfaceId"]);
        if (sid.empty()) sid = "main";
        A2UiSurface &surf = rt.surfaces[sid];
        surf.surface_id = sid;
        std::string rid = to_std_str(br[@"root"]);
        if (!rid.empty()) surf.root_id = rid;
        surf.rendering_begun = true;
    }

    /* 4. deleteSurface */
    NSDictionary *ds = msg[@"deleteSurface"];
    if ([ds isKindOfClass:[NSDictionary class]]) {
        std::string sid = to_std_str(ds[@"surfaceId"]);
        if (!sid.empty()) rt.surfaces.erase(sid);
    }

    return true;
}

static uint32_t submit_component_rec(const A2UiSurface &surf, const std::string &cid,
                                     BloomScene *scene, const BloomTheme *theme,
                                     BloomHandle parent, float avail_w, float avail_h,
                                     std::vector<std::string> &str_pool, uint32_t depth) {
    if (depth > 16u) return 0u;
    auto it = surf.components.find(cid);
    if (it == surf.components.end()) return 0u;
    const A2UiComponent &c = it->second;

    str_pool.push_back(c.id);
    const char *id_c = str_pool.back().c_str();
    uint32_t submitted = 0u;

    if (c.kind == "Column" || c.kind == "Row" || c.kind == "Card") {
        BloomFlexDir dir = (c.kind == "Row") ? BLOOM_FLEX_ROW : BLOOM_FLEX_COL;
        bool is_root = (parent == BLOOM_HANDLE_NULL);
        float panel_w = is_root ? avail_w : 0.0f;
        float panel_h = is_root ? avail_h : (c.kind == "Row" ? 64.0f : (c.children.size() > 2u ? 190.0f : 148.0f));
        float px = is_root ? 240.0f : 0.0f;
        float py = is_root ? 70.0f : 0.0f;

        BloomHandle h = BLOOM_HANDLE_NULL;
        if (c.kind == "Card" || is_root) {
            h = bloom_kit_panel(scene, theme, parent, id_c, nullptr, px, py, panel_w, panel_h, dir);
        } else {
            BloomUiNodeDesc d{};
            d.id = id_c;
            d.parent = parent;
            d.kind = BLOOM_UI_PANEL;
            d.flex_dir = dir;
            d.w = panel_w;
            d.h = panel_h;
            d.pad = 4.0f;
            d.gap = 10.0f;
            d.fill_rgba8 = is_root ? theme->bg_canvas : 0u;
            h = bloom_scene_add_ui(scene, &d);
        }
        submitted += 1u;
        float child_w = (c.kind == "Row" && !c.children.empty())
            ? std::max(140.0f, (avail_w - 48.0f) / (float)c.children.size())
            : std::max(200.0f, avail_w - 36.0f);
        for (const auto &ch_id : c.children) {
            submitted += submit_component_rec(surf, ch_id, scene, theme, h, child_w, panel_h - 24.0f, str_pool, depth + 1u);
        }
    } else if (c.kind == "Text") {
        std::string txt = resolve_str(surf, c.text, c.id);
        str_pool.push_back(txt);
        const char *txt_c = str_pool.back().c_str();
        BloomUiNodeDesc d{};
        d.id = id_c;
        d.parent = parent;
        d.kind = BLOOM_UI_TEXT;
        d.w = 0.0f;
        d.h = (c.usage_hint == "h2") ? 36.0f : 28.0f;
        d.font_px = (c.usage_hint == "h2") ? theme->font_lg : theme->font_md;
        d.text_rgba8 = (c.usage_hint == "h2") ? theme->text_primary : theme->text_muted;
        d.label = txt_c;
        bloom_scene_add_ui(scene, &d);
        submitted += 1u;
    } else if (c.kind == "Button") {
        std::string btn_label = "Action";
        if (!c.children.empty()) {
            auto cit = surf.components.find(c.children.front());
            if (cit != surf.components.end()) {
                btn_label = resolve_str(surf, cit->second.text, c.id);
            }
        }
        str_pool.push_back(btn_label);
        const char *lbl_c = str_pool.back().c_str();
        BloomTheme btn_theme = *theme;
        if (!c.primary) {
            btn_theme.accent = theme->bg_elevated;
            btn_theme.accent_hover = theme->border_subtle;
        }
        bloom_kit_button(scene, &btn_theme, parent, id_c, lbl_c, std::min(260.0f, avail_w), 44.0f);
        submitted += 1u;
    } else if (c.kind == "TextField") {
        std::string ph = resolve_str(surf, c.label, "Input");
        std::string val = resolve_str(surf, c.text, "");
        std::string disp = val.empty() ? ph : (ph + ": " + val);
        str_pool.push_back(disp);
        bloom_kit_text_input(scene, theme, parent, id_c, str_pool.back().c_str(), 0.0f, 44.0f);
        submitted += 1u;
    } else if (c.kind == "CheckBox") {
        std::string lbl = resolve_str(surf, c.label, c.id);
        str_pool.push_back(lbl);
        bloom_kit_checkbox(scene, theme, parent, id_c, str_pool.back().c_str(), 0.0f, 34.0f);
        submitted += 1u;
    } else if (c.kind == "Progress") {
        float t = (float)std::max(0.0, std::min(1.0, resolve_num(surf, c.value, 0.5)));
        bloom_kit_progress(scene, theme, parent, id_c, t, 0.0f, 14.0f);
        submitted += 1u;
    } else if (c.kind == "Divider") {
        BloomUiNodeDesc d{};
        d.id = id_c;
        d.parent = parent;
        d.kind = BLOOM_UI_PANEL;
        d.w = 0.0f;
        d.h = 2.0f;
        d.fill_rgba8 = theme->border_subtle;
        bloom_scene_add_ui(scene, &d);
        submitted += 1u;
    }

    return submitted;
}

static uint32_t a2ui_bloom_submit(const A2UiSurface &surf, BloomScene *scene,
                                  const BloomTheme *theme, std::vector<std::string> &str_pool) {
    bloom_scene_clear_ui(scene);
    str_pool.clear();
    str_pool.reserve(128u);
    if (!surf.rendering_begun || surf.root_id.empty()) return 0u;
    return submit_component_rec(surf, surf.root_id, scene, theme, BLOOM_HANDLE_NULL, 800.0f, 580.0f, str_pool, 0u);
}

static std::string serialize_a2ui_user_action(const A2UiSurface &surf, const std::string &component_id) {
    auto it = surf.components.find(component_id);
    if (it == surf.components.end()) return "";
    const A2UiComponent &c = it->second;
    NSMutableDictionary *ctx = [NSMutableDictionary dictionary];
    for (const auto &ci : c.action.context) {
        std::string v = resolve_str(surf, ci.val, "");
        ctx[[NSString stringWithUTF8String:ci.key.c_str()]] = [NSString stringWithUTF8String:v.c_str()];
    }
    NSDictionary *payload = @{
        @"userAction": @{
            @"name": [NSString stringWithUTF8String:(c.action.name.empty() ? "click" : c.action.name.c_str())],
            @"surfaceId": [NSString stringWithUTF8String:surf.surface_id.c_str()],
            @"sourceComponentId": [NSString stringWithUTF8String:component_id.c_str()],
            @"context": ctx
        }
    };
    NSData *json_data = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
    if (!json_data) return "";
    NSString *s = [[NSString alloc] initWithData:json_data encoding:NSUTF8StringEncoding];
    return to_std_str(s);
}

static std::vector<std::string> load_lines(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return {};
    std::vector<std::string> lines;
    char buf[8192];
    while (fgets(buf, sizeof(buf), fp)) {
        std::string line(buf);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        if (!line.empty()) lines.push_back(std::move(line));
    }
    fclose(fp);
    return lines;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        std::string jsonl_path = "conformance/a2ui_sample.jsonl";
        std::string ppm_path;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--jsonl") == 0 && i + 1 < argc) jsonl_path = argv[++i];
            else if (strcmp(argv[i], "--ppm") == 0 && i + 1 < argc) ppm_path = argv[++i];
        }

        std::vector<std::string> lines = load_lines(jsonl_path.c_str());
        if (lines.size() < 5u) {
            fprintf(stderr, "[FAIL] Expected >= 5 JSONL messages in %s, got %zu\n", jsonl_path.c_str(), lines.size());
            return 1;
        }

        BloomScene *scene = bloom_scene_create();
        BloomGpu *gpu = bloom_gpu_create(nullptr, nullptr);
        if (!scene || !gpu) {
            fprintf(stderr, "[FAIL] BLOOM init failed\n");
            return 1;
        }
        BloomTheme theme = bloom_theme_dark();
        A2UiRuntime rt{};
        std::vector<std::string> str_pool;

        /* 1. Ingest initial surfaceUpdate + dataModelUpdate + beginRendering (first 3 JSONL lines) */
        for (size_t i = 0u; i < 3u; ++i) {
            if (!ingest_a2ui_message(rt, lines[i])) return 1;
        }
        if (rt.rejected_catalog_count == 0u) {
            fprintf(stderr, "[FAIL] Expected disallowed catalog component (RawScript) to be rejected\n");
            return 1;
        }
        auto sit = rt.surfaces.find("main");
        if (sit == rt.surfaces.end() || !sit->second.rendering_begun) {
            fprintf(stderr, "[FAIL] Surface 'main' did not reach beginRendering state\n");
            return 1;
        }

        uint32_t sub0 = a2ui_bloom_submit(sit->second, scene, &theme, str_pool);
        if (sub0 < 8u) {
            fprintf(stderr, "[FAIL] Expected >= 8 submitted A2UI nodes, got %u\n", sub0);
            return 1;
        }
        if (!bloom_gpu_render_headless(gpu, scene, 1280u, 720u, true)) {
            fprintf(stderr, "[FAIL] Headless render 0 failed\n");
            return 1;
        }
        uint32_t chk0 = bloom_gpu_headless_checksum(gpu);
        if (!ppm_path.empty()) bloom_gpu_save_headless_ppm(gpu, ppm_path.c_str());

        /* 2. Grounding SDK roundtrip: locate confirm_btn, click it, emit A2UI userAction JSON */
        BloomSdkSnapshot snap{};
        if (!bloom_sdk_capture_snapshot(gpu, scene, 1280u, 720u, &snap)) {
            fprintf(stderr, "[FAIL] bloom_sdk_capture_snapshot failed\n");
            return 1;
        }
        const BloomSdkEntity *btn = bloom_sdk_find_by_id(&snap, "confirm_btn");
        if (!btn || btn->visible_px == 0u || btn->occluded || !btn->actionable) {
            fprintf(stderr, "[FAIL] confirm_btn not visible/actionable in GPU snapshot (ptr=%p)\n", (const void *)btn);
            bloom_sdk_free_snapshot(&snap);
            return 1;
        }
        if (!bloom_sdk_dispatch_action(scene, &snap, "confirm_btn", BLOOM_SDK_ACT_CLICK, 0.0f)) {
            fprintf(stderr, "[FAIL] bloom_sdk_dispatch_action(confirm_btn) failed\n");
            bloom_sdk_free_snapshot(&snap);
            return 1;
        }
        std::string user_action_json = serialize_a2ui_user_action(sit->second, "confirm_btn");
        if (user_action_json.find("\"userAction\"") == std::string::npos ||
            user_action_json.find("\"confirm_order\"") == std::string::npos ||
            user_action_json.find("N2-HIGH-NA-LOT-884") == std::string::npos) {
            fprintf(stderr, "[FAIL] Unexpected userAction JSON: %s\n", user_action_json.c_str());
            bloom_sdk_free_snapshot(&snap);
            return 1;
        }
        bloom_sdk_free_snapshot(&snap);

        /* 3. Incremental dataModelUpdate -> checksum must change */
        if (!ingest_a2ui_message(rt, lines[3])) return 1;
        a2ui_bloom_submit(sit->second, scene, &theme, str_pool);
        bloom_gpu_render_headless(gpu, scene, 1280u, 720u, true);
        uint32_t chk1 = bloom_gpu_headless_checksum(gpu);
        if (chk1 == chk0) {
            fprintf(stderr, "[FAIL] Incremental dataModelUpdate did not update rendered frame\n");
            return 1;
        }

        /* 4. 300-frame dynamic A2UI rebuild soak */
        std::vector<double> gpu_times;
        gpu_times.reserve(300u);
        for (int f = 0; f < 300; ++f) {
            a2ui_bloom_submit(sit->second, scene, &theme, str_pool);
            bloom_gpu_render_headless(gpu, scene, 1280u, 720u, true);
            gpu_times.push_back(bloom_gpu_get_stats(gpu).last_gpu_ms);
        }
        std::sort(gpu_times.begin(), gpu_times.end());
        double med_ms = gpu_times[gpu_times.size() / 2u];
        double p99_ms = gpu_times[(gpu_times.size() * 99u) / 100u];

        /* 5. deleteSurface lifecycle check */
        if (!ingest_a2ui_message(rt, lines[4])) return 1;
        if (!rt.surfaces.empty()) {
            fprintf(stderr, "[FAIL] deleteSurface did not remove surface 'main'\n");
            return 1;
        }

        printf("[A2UI-BLOOM-SWAP] PASS: nodes=%u rejected_catalog=%u confirm_px=%u chk0=0x%08x->chk1=0x%08x | 300f med=%.3f ms p99=%.3f ms\n",
               sub0, rt.rejected_catalog_count, btn->visible_px, chk0, chk1, med_ms, p99_ms);
        printf("[A2UI-USER-ACTION] %s\n", user_action_json.c_str());

        if (med_ms >= 1.5) {
            fprintf(stderr, "[FAIL] A2UI soak med GPU %.3f ms >= 1.5 ms\n", med_ms);
            return 1;
        }

        bloom_gpu_destroy(gpu);
        bloom_scene_destroy(scene);
        return 0;
    }
}
