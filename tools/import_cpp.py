"""Generate a KIRX module beside a C++ header using optional libclang bindings."""

import argparse
import re
import sys
from pathlib import Path

from clang.cindex import AccessSpecifier, CursorKind as Kind, Diagnostic, Index, TypeKind


SCALARS = {
    TypeKind.VOID: "void", TypeKind.BOOL: "bool",
    TypeKind.FLOAT: "f32", TypeKind.DOUBLE: "f64",
    TypeKind.INT: "i32", TypeKind.UINT: "u32",
    TypeKind.SHORT: "i16", TypeKind.USHORT: "u16",
    TypeKind.SCHAR: "i8", TypeKind.UCHAR: "u8",
    TypeKind.LONGLONG: "i64", TypeKind.ULONGLONG: "u64",
}


CPP = dict(zip(SCALARS.values(), (
    "void", "bool", "float", "double", "int", "unsigned int", "short",
    "unsigned short", "signed char", "unsigned char", "long long", "unsigned long long",
), strict=True))


RECORDS = (Kind.STRUCT_DECL, Kind.CLASS_DECL, Kind.CLASS_TEMPLATE)
TEMPLATE_PARAMS = (Kind.TEMPLATE_TYPE_PARAMETER, Kind.TEMPLATE_NON_TYPE_PARAMETER,
                   Kind.TEMPLATE_TEMPLATE_PARAMETER)


def type_group(value):
    group = tuple(part.strip() for part in value.split(","))
    if any(t not in CPP or t == "void" for t in group):
        raise argparse.ArgumentTypeError(f"unsupported type group: {value}")
    return group


def bindings(children, groups):
    params = [child for child in children if child.kind in TEMPLATE_PARAMS]
    if not params or any(p.kind != Kind.TEMPLATE_TYPE_PARAMETER or not p.spelling
                         for p in params):
        return
    for group in dict.fromkeys(groups):
        if len(group) == len(params):
            yield dict(zip((p.spelling for p in params), group, strict=True))


def scalar(t, mapping):
    return mapping.get(t.spelling.removeprefix("const "), SCALARS.get(t.get_canonical().kind))


def parameter(t, mapping):
    if t.kind != TypeKind.LVALUEREFERENCE:
        value = scalar(t, mapping)
        return (value, CPP[value]) if value else None
    target = t.get_pointee()
    value = scalar(target, mapping)
    if not value or target.is_volatile_qualified():
        return None
    if target.is_const_qualified():
        return value, f"const {CPP[value]}&"
    return f"ref {value}", f"{CPP[value]}&"


def records(node, types):
    if not node.is_definition() or not re.fullmatch(r"[A-Za-z_]\w*", node.spelling):
        return
    children = list(node.get_children())
    substitutions = [({}, node.spelling, node.spelling)]
    if node.kind == Kind.CLASS_TEMPLATE:
        substitutions = []
        for mapping in bindings(children, types):
            args = ", ".join(CPP[t] for t in mapping.values())
            suffix = "_".join(mapping.values())
            substitutions.append((mapping, f"{node.spelling}_{suffix}", f"{node.spelling}<{args}>"))
    for mapping, alias, native in substitutions:
        methods = []
        for method in children:
            if method.access_specifier != AccessSpecifier.PUBLIC:
                continue
            if method.kind not in (Kind.CONSTRUCTOR, Kind.CXX_METHOD):
                continue
            if method.type.is_function_variadic() or method.is_deleted_method():
                continue
            args = [parameter(p.type, mapping) for p in method.get_arguments()]
            if None in args:
                continue
            parameters = ", ".join(f"{t[0]} arg{i}" for i, t in enumerate(args))
            if method.kind == Kind.CONSTRUCTOR:
                methods.append(f"        {alias}({parameters});")
                continue
            result = scalar(method.result_type, mapping)
            if not result or not re.fullmatch(r"[A-Za-z_]\w*", method.spelling):
                continue
            prefix = "static " if method.is_static_method() else ""
            suffix = " const" if method.is_const_method() else ""
            methods.append(f"        {prefix}{result} {method.spelling}({parameters}){suffix};")
        if methods:
            yield alias, native, methods


def declarations(parent, header, namespace=()):
    for node in parent.get_children():
        if not node.location.file or Path(node.location.file.name).resolve() != header:
            continue
        if node.kind == Kind.NAMESPACE and node.spelling:
            yield from declarations(node, header, namespace + (node.spelling,))
        elif node.kind == Kind.LINKAGE_SPEC:
            yield from declarations(node, header, namespace)
        elif node.kind in (Kind.FUNCTION_DECL, Kind.FUNCTION_TEMPLATE, *RECORDS):
            yield namespace, node


def signatures(node, types):
    if not re.fullmatch(r'[a-zA-Z_]\w*', node.spelling) or node.type.is_function_variadic():
        return
    children = list(node.get_children())
    params = [child.type for child in children if child.kind == Kind.PARM_DECL]
    choices = bindings(children, types) if node.kind == Kind.FUNCTION_TEMPLATE else [{}]
    for mapping in choices:
        result = scalar(node.result_type, mapping)
        args = [parameter(t, mapping) for t in params]
        if not result or None in args:
            continue
        # For non-deducible types give each specialization a distinct KIRX name.
        explicit = not all(any(t.spelling in (name, f"const {name} &", f"{name} &")
                               for t in params) for name in mapping)
        suffix = "_" + "_".join(mapping.values()) if explicit else ""
        native = node.spelling
        if mapping:
            native += "<" + ", ".join(CPP[t] for t in mapping.values()) + ">"
        yield node.spelling + suffix, native, result, args


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("header", type=Path)
    parser.add_argument("-o", "--output", type=Path, required=True, help="New .kirx file beside the header")
    parser.add_argument("--type", action="append", default=[],
                        type=type_group,
                        help="Concrete template arguments, e.g. i32,f64 (repeatable)")
    parser.add_argument("--flag", action="append", default=[], help="Clang option, e.g. --flag=-Iinc")
    args = parser.parse_args()
    header = args.header.resolve(strict=True)
    if any(c in header.name for c in '"\\\n\r'):
        parser.error("unsupported header name")
    output = args.output.absolute()
    if output.suffix != ".kirx" or output.parent.resolve() != header.parent:
        parser.error("output must be a .kirx file beside the header")
    unit = Index.create().parse(str(header), args=["-x", "c++", "-std=c++23", *args.flag])
    for diagnostic in unit.diagnostics:
        if diagnostic.severity >= Diagnostic.Error:
            parser.error(str(diagnostic))
    bridge = header.with_name(header.name + ".kirx.hpp")
    if output.exists() or bridge.exists():
        parser.error("output or bridge already exists")
    ns = "kirx_import_" + output.stem.encode().hex()
    wrappers = ["#pragma once", f'#include "{header.name}"', f"namespace {ns} {{"]
    declarations_out = []
    seen = {}
    for namespace, node in declarations(unit.cursor, header):
        if node.kind in RECORDS:
            for alias, native, methods in records(node, args.type):
                if alias in seen:
                    parser.error(f"duplicate class name {alias}")
                seen[alias] = native
                qualified = "::" + "::".join((*namespace, native))
                wrappers.append(f"using {alias} = {qualified};")
                declarations_out.extend([f"    public struct {alias} {{", *methods, "    }"])
            continue
        signatures_for_node = list(signatures(node, args.type))
        if not signatures_for_node:
            print(f"Skipping {node.displayname}", file=sys.stderr)
        for name, native, result, arguments in signatures_for_node:
            params = [arg[0] for arg in arguments]
            native_types = [arg[1] for arg in arguments]
            qualified = "::" + "::".join((*namespace, native))
            key = (name, *params)
            if key in seen:
                if seen[key] != (qualified, result, native_types):
                    parser.error(f"ambiguous KIRX signature for {qualified}")
                continue
            seen[key] = (qualified, result, native_types)
            kirx_args = ", ".join(f"{t} arg{i}" for i, t in enumerate(params))
            declarations_out.append(f"    public {result} {name}({kirx_args});")
            # Select the concrete overload before KIRX's integer conversions.
            cpp_args = ", ".join(f"{t} arg{i}" for i, t in enumerate(native_types))
            types = ", ".join(native_types)
            values = ", ".join(f"arg{i}" for i in range(len(params)))
            wrappers.extend([
                f"inline {CPP[result]} {name}({cpp_args}) {{",
                f"    auto fn = static_cast<{CPP[result]} (*)({types})>(&{qualified});",
                f"    return fn({values});",
                "}",
            ])
    if not declarations_out:
        parser.error("no supported declarations")
    with bridge.open("x", encoding="utf-8") as cpp:
        try:
            with output.open("x", encoding="utf-8") as module:
                print(*wrappers, "}", sep="\n", file=cpp)
                print(f'import cpp "{bridge.name}";', file=module)
                print(f'extern cpp "{ns}" {{', file=module)
                print(*declarations_out, "}", sep="\n", file=module)
        except OSError:
            bridge.unlink(missing_ok=True)
            raise


if __name__ == "__main__":
    main()
