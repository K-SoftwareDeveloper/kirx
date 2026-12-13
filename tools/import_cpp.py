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


def scalar(t, mapping):
    return mapping.get(t.spelling, SCALARS.get(t.get_canonical().kind))


def records(node, types):
    if not node.is_definition() or not re.fullmatch(r"[A-Za-z_]\w*", node.spelling):
        return
    children = list(node.get_children())
    substitutions = [({}, node.spelling, node.spelling)]
    if node.kind == Kind.CLASS_TEMPLATE:
        params = [c for c in children if c.kind in TEMPLATE_PARAMS]
        if len(params) != 1 or params[0].kind != Kind.TEMPLATE_TYPE_PARAMETER:
            return
        substitutions = [({params[0].spelling: t}, f"{node.spelling}_{t}",
                          f"{node.spelling}<{CPP[t]}>") for t in types]
    for mapping, alias, native in substitutions:
        methods = []
        for method in children:
            if method.access_specifier != AccessSpecifier.PUBLIC:
                continue
            if method.kind not in (Kind.CONSTRUCTOR, Kind.CXX_METHOD):
                continue
            if method.type.is_function_variadic() or method.is_deleted_method():
                continue
            args = [scalar(p.type, mapping) for p in method.get_arguments()]
            if None in args:
                continue
            parameters = ", ".join(f"{t} arg{i}" for i, t in enumerate(args))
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
    template = [
        child for child in children if child.kind in TEMPLATE_PARAMS]
    substitutions = [{}]
    if node.kind == Kind.FUNCTION_TEMPLATE:
        if len(template) != 1 or template[0].kind != Kind.TEMPLATE_TYPE_PARAMETER:
            return
        name = template[0].spelling
        if not any(p.spelling == name for p in params):
            return
        substitutions = [{name: t} for t in types]
    for mapping in substitutions:
        converted = [scalar(t, mapping) for t in [node.result_type, *params]]
        if None in converted:
            continue
        yield tuple(converted)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("header", type=Path)
    parser.add_argument("-o", "--output", type=Path, required=True, help="New .kirx file beside the header")
    parser.add_argument("--type", action="append", default=[],
                        choices=sorted(set(SCALARS.values()) - {"void"}),
                        help="Instantiate single-type function templates (repeatable)")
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
        for result, *params in signatures_for_node:
            name = node.spelling
            qualified = "::" + "::".join((*namespace, name))
            key = (name, *params)
            if key in seen:
                if seen[key] != (qualified, result):
                    parser.error(f"ambiguous KIRX signature for {qualified}")
                continue
            seen[key] = (qualified, result)
            kirx_args = ", ".join(f"{t} arg{i}" for i, t in enumerate(params))
            declarations_out.append(f"    public {result} {name}({kirx_args});")
            # Select the concrete overload before KIRX's integer conversions.
            cpp_args = ", ".join(f"{CPP[t]} arg{i}" for i, t in enumerate(params))
            types = ", ".join(CPP[t] for t in params)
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
