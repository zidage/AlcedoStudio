//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "image/file_metadata.hpp"

namespace alcedo {
namespace {

constexpr std::string_view kRdfNamespace = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";

[[noreturn]] void          ThrowMalformed(std::string_view what) {
  throw FileMetadataError("XMP packet is not well-formed XML: " + std::string(what));
}

auto IsXmlSpace(char ch) -> bool { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'; }

auto IsNameChar(char ch) -> bool {
  const auto byte = static_cast<unsigned char>(ch);
  return byte >= 0x80 || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
         (ch >= '0' && ch <= '9') || ch == '_' || ch == ':' || ch == '-' || ch == '.';
}

auto Trim(std::string_view text) -> std::string_view {
  while (!text.empty() && IsXmlSpace(text.front())) text.remove_prefix(1);
  while (!text.empty() && IsXmlSpace(text.back())) text.remove_suffix(1);
  return text;
}

void AppendUtf8(std::string& out, uint32_t code_point) {
  if (code_point < 0x80) {
    out.push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (code_point >> 6)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else if (code_point < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (code_point >> 12)));
    out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (code_point >> 18)));
    out.push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  }
}

/// @p text with the five predefined entities and the character references replaced.
auto DecodeEntities(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size());
  std::size_t pos = 0;
  while (pos < text.size()) {
    if (text[pos] != '&') {
      out.push_back(text[pos++]);
      continue;
    }
    const std::size_t end = text.find(';', pos);
    if (end == std::string_view::npos) ThrowMalformed("an entity reference has no ';'");
    const std::string_view name = text.substr(pos + 1, end - pos - 1);
    if (name == "lt") {
      out.push_back('<');
    } else if (name == "gt") {
      out.push_back('>');
    } else if (name == "amp") {
      out.push_back('&');
    } else if (name == "quot") {
      out.push_back('"');
    } else if (name == "apos") {
      out.push_back('\'');
    } else if (name.size() >= 2 && name[0] == '#') {
      const bool       hex    = name[1] == 'x' || name[1] == 'X';
      std::string_view digits = name.substr(hex ? 2 : 1);
      if (digits.empty() || digits.size() > 8) ThrowMalformed("invalid character reference");
      uint32_t code_point = 0;
      for (const char ch : digits) {
        uint32_t digit = 0;
        if (ch >= '0' && ch <= '9') {
          digit = static_cast<uint32_t>(ch - '0');
        } else if (hex && ch >= 'a' && ch <= 'f') {
          digit = static_cast<uint32_t>(ch - 'a' + 10);
        } else if (hex && ch >= 'A' && ch <= 'F') {
          digit = static_cast<uint32_t>(ch - 'A' + 10);
        } else {
          ThrowMalformed("invalid character reference");
        }
        code_point = code_point * (hex ? 16u : 10u) + digit;
      }
      if (code_point > 0x10FFFF) ThrowMalformed("invalid character reference");
      AppendUtf8(out, code_point);
    } else {
      ThrowMalformed("unknown entity reference");
    }
    pos = end + 1;
  }
  return out;
}

struct XmlAttribute {
  std::string name;
  std::string value;
};

enum class XmlTokenKind : uint8_t { StartTag, EndTag, Text, End };

struct XmlToken {
  XmlTokenKind              kind = XmlTokenKind::End;
  /// Element name of a start or end tag.
  std::string               name;
  std::vector<XmlAttribute> attributes;
  bool                      self_closing = false;
  /// Character data of a text token, with the entities replaced.
  std::string               text;
};

/// Tokens of an XML document: start tags, end tags and character data. Declarations, processing
/// instructions and comments are skipped.
class XmlScanner {
 public:
  explicit XmlScanner(std::string_view text) : text_(text) {}

  auto Next() -> XmlToken {
    while (pos_ < text_.size()) {
      if (text_[pos_] != '<') {
        const std::size_t end = text_.find('<', pos_);
        const auto raw = text_.substr(pos_, end == std::string_view::npos ? end : end - pos_);
        pos_           = end == std::string_view::npos ? text_.size() : end;
        return {.kind = XmlTokenKind::Text, .text = DecodeEntities(raw)};
      }
      if (StartsWith("<?")) {
        SkipPast("?>");
      } else if (StartsWith("<!--")) {
        SkipPast("-->");
      } else if (StartsWith("<![CDATA[")) {
        const std::size_t begin = pos_ + 9;
        SkipPast("]]>");
        return {.kind = XmlTokenKind::Text,
                .text = std::string(text_.substr(begin, pos_ - 3 - begin))};
      } else if (StartsWith("<!")) {
        SkipPast(">");
      } else if (StartsWith("</")) {
        pos_ += 2;
        XmlToken token{.kind = XmlTokenKind::EndTag, .name = ReadName()};
        SkipSpace();
        Expect('>');
        return token;
      } else {
        ++pos_;
        return ReadStartTag();
      }
    }
    return {};
  }

 private:
  auto StartsWith(std::string_view prefix) const -> bool {
    return text_.substr(pos_, prefix.size()) == prefix;
  }

  void SkipPast(std::string_view terminator) {
    const std::size_t end = text_.find(terminator, pos_);
    if (end == std::string_view::npos) ThrowMalformed("a markup section is not closed");
    pos_ = end + terminator.size();
  }

  void SkipSpace() {
    while (pos_ < text_.size() && IsXmlSpace(text_[pos_])) ++pos_;
  }

  void Expect(char ch) {
    if (pos_ >= text_.size() || text_[pos_] != ch) ThrowMalformed("unexpected character in a tag");
    ++pos_;
  }

  auto ReadName() -> std::string {
    const std::size_t begin = pos_;
    while (pos_ < text_.size() && IsNameChar(text_[pos_])) ++pos_;
    if (pos_ == begin) ThrowMalformed("a name is missing");
    return std::string(text_.substr(begin, pos_ - begin));
  }

  auto ReadStartTag() -> XmlToken {
    XmlToken token{.kind = XmlTokenKind::StartTag, .name = ReadName()};
    while (true) {
      SkipSpace();
      if (pos_ >= text_.size()) ThrowMalformed("a start tag is not closed");
      if (text_[pos_] == '>') {
        ++pos_;
        return token;
      }
      if (StartsWith("/>")) {
        pos_ += 2;
        token.self_closing = true;
        return token;
      }
      XmlAttribute attribute{.name = ReadName()};
      SkipSpace();
      Expect('=');
      SkipSpace();
      if (pos_ >= text_.size() || (text_[pos_] != '"' && text_[pos_] != '\'')) {
        ThrowMalformed("an attribute value is not quoted");
      }
      const char        quote = text_[pos_++];
      const std::size_t end   = text_.find(quote, pos_);
      if (end == std::string_view::npos) ThrowMalformed("an attribute value is not closed");
      attribute.value = DecodeEntities(text_.substr(pos_, end - pos_));
      pos_            = end + 1;
      token.attributes.push_back(std::move(attribute));
    }
  }

  std::string_view text_;
  std::size_t      pos_ = 0;
};

/// What an open element is in the RDF/XML of an XMP packet.
enum class XmpNodeRole : uint8_t {
  /// An element outside `rdf:RDF`, such as `x:xmpmeta`.
  Outside,
  Rdf,
  Description,
  /// A property or a structure field.
  Property,
  /// `rdf:Seq`, `rdf:Bag` or `rdf:Alt`.
  Array,
  /// `rdf:li` or `rdf:value`: a value of the enclosing property.
  Item,
};

struct XmpOpenElement {
  std::string                                      name;
  std::vector<std::pair<std::string, std::string>> namespaces;
  XmpNodeRole                                      role = XmpNodeRole::Outside;
  /// Qualified names from the top-level property down to this element; empty above properties.
  std::string                                      path;
  /// Namespace and local name of the property that a value of this element belongs to.
  std::string                                      namespace_uri;
  std::string                                      local_name;
  bool                                             top_level           = false;
  bool                                             has_child_element   = false;
  /// The element has field attributes or `rdf:resource`, so it has no text value of its own.
  bool                                             has_value_attribute = false;
  std::string                                      text;
};

class XmpPacketReader {
 public:
  auto Read(std::string_view packet) -> std::vector<XmpProperty> {
    XmlScanner scanner(packet);
    while (true) {
      XmlToken token = scanner.Next();
      switch (token.kind) {
        case XmlTokenKind::End:
          if (!open_.empty()) ThrowMalformed("an element is not closed");
          return std::move(properties_);
        case XmlTokenKind::Text:
          if (!open_.empty()) open_.back().text += token.text;
          break;
        case XmlTokenKind::StartTag:
          Open(token);
          if (token.self_closing) Close(token.name);
          break;
        case XmlTokenKind::EndTag:
          Close(token.name);
          break;
      }
    }
  }

 private:
  auto ResolveNamespace(std::string_view prefix, const XmpOpenElement& element) const
      -> std::string {
    for (const auto& [declared, uri] : element.namespaces) {
      if (declared == prefix) return uri;
    }
    for (auto it = open_.rbegin(); it != open_.rend(); ++it) {
      for (const auto& [declared, uri] : it->namespaces) {
        if (declared == prefix) return uri;
      }
    }
    return {};
  }

  /// Namespace URI and local name of the qualified name @p name.
  auto Split(const std::string& name, const XmpOpenElement& element) const
      -> std::pair<std::string, std::string> {
    const std::size_t colon = name.find(':');
    if (colon == std::string::npos) return {ResolveNamespace("", element), name};
    return {ResolveNamespace(std::string_view(name).substr(0, colon), element),
            name.substr(colon + 1)};
  }

  void Emit(const std::string& namespace_uri, const std::string& local_name,
            const std::string& path, std::string value, bool top_level) {
    properties_.push_back({.namespace_uri = namespace_uri,
                           .name          = local_name,
                           .path          = path,
                           .value         = std::move(value),
                           .top_level     = top_level});
  }

  void Open(const XmlToken& token) {
    XmpOpenElement element{.name = token.name};
    for (const auto& attribute : token.attributes) {
      if (attribute.name == "xmlns") {
        element.namespaces.emplace_back("", attribute.value);
      } else if (attribute.name.starts_with("xmlns:")) {
        element.namespaces.emplace_back(attribute.name.substr(6), attribute.value);
      }
    }

    const XmpOpenElement* parent = open_.empty() ? nullptr : &open_.back();
    if (parent != nullptr) open_.back().has_child_element = true;
    const XmpNodeRole parent_role = parent != nullptr ? parent->role : XmpNodeRole::Outside;
    const auto [namespace_uri, local_name] = Split(token.name, element);
    const bool rdf                         = namespace_uri == kRdfNamespace;

    if (rdf && local_name == "RDF") {
      element.role = XmpNodeRole::Rdf;
    } else if (parent_role == XmpNodeRole::Outside) {
      element.role = XmpNodeRole::Outside;
    } else if (rdf && local_name == "Description") {
      element.role      = XmpNodeRole::Description;
      element.path      = parent->path;
      element.top_level = parent_role == XmpNodeRole::Rdf;
    } else if (rdf && (local_name == "Seq" || local_name == "Bag" || local_name == "Alt")) {
      element.role = XmpNodeRole::Array;
    } else if (rdf && (local_name == "li" || local_name == "value")) {
      element.role = XmpNodeRole::Item;
    } else if (!rdf && parent_role != XmpNodeRole::Rdf && parent_role != XmpNodeRole::Array) {
      element.role          = XmpNodeRole::Property;
      element.path          = parent->path.empty() ? token.name : parent->path + "/" + token.name;
      element.namespace_uri = namespace_uri;
      element.local_name    = local_name;
      element.top_level     = parent->path.empty();
    } else {
      element.role = XmpNodeRole::Outside;
    }
    if ((element.role == XmpNodeRole::Array || element.role == XmpNodeRole::Item) &&
        parent != nullptr) {
      element.path          = parent->path;
      element.namespace_uri = parent->namespace_uri;
      element.local_name    = parent->local_name;
      element.top_level     = parent->top_level;
    }

    if (element.role == XmpNodeRole::Description || element.role == XmpNodeRole::Property ||
        element.role == XmpNodeRole::Item) {
      ReadAttributeProperties(token, element);
    }
    open_.push_back(std::move(element));
  }

  /// Attributes of a description, property or item: properties or structure fields, and an
  /// `rdf:resource` value.
  void ReadAttributeProperties(const XmlToken& token, XmpOpenElement& element) {
    for (const auto& attribute : token.attributes) {
      if (attribute.name == "xmlns" || attribute.name.starts_with("xmlns:") ||
          attribute.name.starts_with("xml:")) {
        continue;
      }
      const auto [namespace_uri, local_name] = Split(attribute.name, element);
      if (namespace_uri == kRdfNamespace) {
        if (local_name == "resource" && element.role != XmpNodeRole::Description) {
          element.has_value_attribute = true;
          Emit(element.namespace_uri, element.local_name, element.path, attribute.value,
               element.top_level);
        }
        continue;
      }
      const bool        top_level = element.role == XmpNodeRole::Description && element.top_level;
      const std::string path =
          element.path.empty() ? attribute.name : element.path + "/" + attribute.name;
      if (element.role != XmpNodeRole::Description) element.has_value_attribute = true;
      Emit(namespace_uri, local_name, path, attribute.value, top_level);
    }
  }

  void Close(const std::string& name) {
    if (open_.empty() || open_.back().name != name) ThrowMalformed("an end tag does not match");
    XmpOpenElement element = std::move(open_.back());
    open_.pop_back();
    if ((element.role == XmpNodeRole::Property || element.role == XmpNodeRole::Item) &&
        !element.has_child_element && !element.has_value_attribute) {
      Emit(element.namespace_uri, element.local_name, element.path, std::string(Trim(element.text)),
           element.top_level);
    }
  }

  std::vector<XmpOpenElement> open_;
  std::vector<XmpProperty>    properties_;
};

}  // namespace

auto ParseXmpPacket(std::string_view packet) -> std::vector<XmpProperty> {
  return XmpPacketReader{}.Read(packet);
}

auto FindXmpProperty(std::span<const XmpProperty> properties, std::string_view namespace_uri,
                     std::string_view name) -> const XmpProperty* {
  for (const auto& property : properties) {
    if (property.top_level && property.namespace_uri == namespace_uri && property.name == name) {
      return &property;
    }
  }
  return nullptr;
}

}  // namespace alcedo
