#ifndef SCHEMACHECK_H
#define SCHEMACHECK_H

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

// The JSON Schema subset the MCP tool schemas use (MCP plan 2.6): type
// (string or array of strings; "integer" = a number without a fraction),
// properties, required, items, enum, minimum, maximum, minItems, maxItems,
// additionalProperties (bool), description, default, title. Nothing else:
// no $ref, no oneOf/anyOf/allOf, no format. Qt Core only (unit-tested in
// tests/unit/tst_schemacheck; tests/mcp/schema_check.py is the stdlib
// Python twin the MCP tests use).
namespace SchemaCheck {

// "" when `value` is valid against `schema`; otherwise one message naming
// the offending path, e.g. "limit must be <= 1000", "unknown argument
// 'foo' (valid: a, b)". `path` is the prefix for nested names ("" = the
// arguments object itself).
QString validate(const QJsonObject &schema, const QJsonValue &value, const QString &path = QString());

// "" when `schema` only uses the subset above (recursively); otherwise
// what is wrong. Used by the unit test and a debug check at registration.
QString checkSubset(const QJsonObject &schema, const QString &path = QStringLiteral("$"));

} // namespace SchemaCheck

#endif // SCHEMACHECK_H
