// MiniXml.h - a small, dependency-free XML reader (elements + attributes).
// Enough for Stutter Edit bank files. Not realtime-safe: use at load time only.
#pragma once

#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace xml
{
struct Element
{
    std::string tag;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::vector<std::unique_ptr<Element>> children;

    bool has (const char* name) const
    {
        for (auto& a : attrs) if (a.first == name) return true;
        return false;
    }
    std::string attr (const char* name, const std::string& def = {}) const
    {
        for (auto& a : attrs) if (a.first == name) return a.second;
        return def;
    }
    double num (const char* name, double def) const
    {
        for (auto& a : attrs) if (a.first == name) return std::strtod (a.second.c_str(), nullptr);
        return def;
    }
    const Element* child (const char* name) const
    {
        for (auto& c : children) if (c->tag == name) return c.get();
        return nullptr;
    }
    template <typename F> void forEach (const char* name, F&& f) const
    {
        for (auto& c : children) if (c->tag == name) f (*c);
    }
};

namespace detail
{
    inline void decodeEntities (std::string& s)
    {
        if (s.find ('&') == std::string::npos) return;
        std::string out;
        out.reserve (s.size());
        for (size_t i = 0; i < s.size(); ++i)
        {
            if (s[i] != '&') { out += s[i]; continue; }
            const size_t semi = s.find (';', i);
            if (semi == std::string::npos) { out += s[i]; continue; }
            const std::string ent = s.substr (i + 1, semi - i - 1);
            if (ent == "amp") out += '&';
            else if (ent == "lt") out += '<';
            else if (ent == "gt") out += '>';
            else if (ent == "quot") out += '"';
            else if (ent == "apos") out += '\'';
            else if (! ent.empty() && ent[0] == '#')
            {
                const long code = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X') ? std::strtol (ent.c_str() + 2, nullptr, 16)
                                                                                     : std::strtol (ent.c_str() + 1, nullptr, 10);
                out += code > 0 && code < 128 ? (char) code : '?';
            }
            else { out += s.substr (i, semi - i + 1); }
            i = semi;
        }
        s.swap (out);
    }

    struct Parser
    {
        const std::string& s;
        size_t p = 0;

        bool skipSpace() { while (p < s.size() && (unsigned char) s[p] <= ' ') ++p; return p < s.size(); }

        // skips <?...?>, <!-- ... -->, <!DOCTYPE ...> and text; returns true at the start of an element tag
        bool skipToTag()
        {
            while (p < s.size())
            {
                const size_t lt = s.find ('<', p);
                if (lt == std::string::npos) { p = s.size(); return false; }
                p = lt;
                if (s.compare (p, 4, "<!--") == 0) { const size_t e = s.find ("-->", p); p = e == std::string::npos ? s.size() : e + 3; continue; }
                if (s.compare (p, 2, "<?") == 0)   { const size_t e = s.find ("?>", p);  p = e == std::string::npos ? s.size() : e + 2; continue; }
                if (s.compare (p, 9, "<![CDATA[") == 0) { const size_t e = s.find ("]]>", p); p = e == std::string::npos ? s.size() : e + 3; continue; }
                if (s.compare (p, 2, "<!") == 0)   { const size_t e = s.find ('>', p);   p = e == std::string::npos ? s.size() : e + 1; continue; }
                return true;
            }
            return false;
        }

        std::unique_ptr<Element> element (int depth)
        {
            if (depth > 64 || p >= s.size() || s[p] != '<') return nullptr;
            ++p;
            auto e = std::make_unique<Element>();
            while (p < s.size() && (unsigned char) s[p] > ' ' && s[p] != '>' && s[p] != '/') e->tag += s[p++];
            if (e->tag.empty()) return nullptr;

            // attributes
            for (;;)
            {
                if (! skipSpace()) return nullptr;
                if (s[p] == '/') { if (p + 1 < s.size() && s[p + 1] == '>') { p += 2; return e; } return nullptr; }
                if (s[p] == '>') { ++p; break; }
                std::string name;
                while (p < s.size() && s[p] != '=' && (unsigned char) s[p] > ' ' && s[p] != '>' && s[p] != '/') name += s[p++];
                skipSpace();
                if (p >= s.size() || s[p] != '=') { e->attrs.push_back ({ name, "" }); continue; }
                ++p;
                skipSpace();
                if (p >= s.size()) return nullptr;
                const char q = s[p];
                if (q != '"' && q != '\'') return nullptr;
                const size_t end = s.find (q, p + 1);
                if (end == std::string::npos) return nullptr;
                std::string value = s.substr (p + 1, end - p - 1);
                decodeEntities (value);
                e->attrs.push_back ({ name, value });
                p = end + 1;
            }

            // children until </tag>
            for (;;)
            {
                if (! skipToTag()) return e; // tolerate a truncated file
                if (s.compare (p, 2, "</") == 0)
                {
                    const size_t gt = s.find ('>', p);
                    p = gt == std::string::npos ? s.size() : gt + 1;
                    return e;
                }
                auto c = element (depth + 1);
                if (c == nullptr) return e;
                e->children.push_back (std::move (c));
            }
        }
    };
} // namespace detail

inline std::unique_ptr<Element> parse (const std::string& text)
{
    detail::Parser ps { text };
    if (! ps.skipToTag()) return nullptr;
    return ps.element (0);
}
} // namespace xml
