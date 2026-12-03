// The shared refusal cases (tests/policy/refusal_cases.json), read for a C++ answerer: each case's string fields, its
// "write" as "true" or "false", the corpus's sites and its credentials text. A test answers the cases of its site and
// refuses a case of a site the corpus does not name (refusalSitesKnown), as every answerer does. The file is read from
// the path the test is given; nothing else is touched.
#pragma once

#include "pr/json.h"

#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nexus::test {

struct RefusalCorpus {
    std::vector<std::string> sites;
    std::string credentials;
    std::vector<std::map<std::string, std::string>> cases;
    std::string error;  // why the file could not be read; empty when it was
};

inline const std::vector<std::string>& refusalSitesKnown() {
    static const std::vector<std::string> sites{"way-out", "tool-grants", "registry", "credentials", "secret-ask"};
    return sites;
}

inline RefusalCorpus readRefusalCases(const char* path) {
    RefusalCorpus c;
    std::FILE* f = std::fopen(path, "rb");
    if (f == nullptr) {
        c.error = std::string("cannot open ") + path;
        return c;
    }
    std::string text;
    char buf[4096];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
    std::fclose(f);
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    PrJson* d = doc.get();
    if (d == nullptr || !prJsonParse(d, PrStringView{text.data(), text.size()}, nullptr)) {
        c.error = std::string(path) + " is not JSON";
        return c;
    }
    const auto str = [d](PrJsonValueIndex i) {
        const PrStringView s = prJsonString(d, i);
        return std::string(s.data ? s.data : "", s.size);
    };
    const PrJsonValueIndex sites = prJsonMember(d, 0, PrStringView{"sites", 5});
    for (PrJsonValueIndex i = prJsonFirst(d, sites); i != kPrJsonMissing; i = prJsonAfter(d, sites, i))
        c.sites.push_back(str(i));
    const PrJsonValueIndex creds = prJsonMember(d, 0, PrStringView{"credentials", 11});
    if (creds != kPrJsonMissing) c.credentials = str(creds);
    const PrJsonValueIndex cases = prJsonMember(d, 0, PrStringView{"cases", 5});
    for (PrJsonValueIndex i = prJsonFirst(d, cases); i != kPrJsonMissing; i = prJsonAfter(d, cases, i)) {
        std::map<std::string, std::string> row;
        for (PrJsonValueIndex k = prJsonFirst(d, i); k != kPrJsonMissing; k = prJsonAfter(d, i, k)) {
            const PrJsonValueIndex v = k + 1;
            const PrJsonKind kind = prJsonKind(d, v);
            if (kind == PrJsonKind_String) row[str(k)] = str(v);
            else if (kind == PrJsonKind_True || kind == PrJsonKind_False) row[str(k)] = kind == PrJsonKind_True ? "true" : "false";
        }
        c.cases.push_back(std::move(row));
    }
    if (c.sites != refusalSitesKnown()) c.error = "the corpus's sites are not the ones the answerers know";
    if (c.cases.empty()) c.error = "the corpus has no case";
    return c;
}

}  // namespace nexus::test
