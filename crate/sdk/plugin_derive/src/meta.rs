//! The lines the macros write to `WEB0_META_OUT` at compile time: the
//! signatures, the names and the docs of the plugin, for the JSDoc stubs of
//! 0309. One record a line, fields split by tabs, a record whose fields are not
//! known yet left short.

use std::{
  env,
  fs::OpenOptions,
  io::{self, Write as _},
  path::Path,
  sync::Mutex,
};

use proc_macro2::Span;
use quote::quote;
use syn::Error;

use crate::sig::{self, FnSpec, Receiver};

/// The writes of this compile share the file.
static WRITE: Mutex<()> = Mutex::new(());

/// Appends one record to the file of `WEB0_META_OUT`, where the variable is
/// set at the compile that expands the macro. A file that cannot be written is
/// a compile error, not a metadata file with a record missing.
fn emit(line: &str) -> syn::Result<()> {
  let Some(path) = env::var_os("WEB0_META_OUT") else {
    return Ok(());
  };
  let _guard = WRITE.lock().unwrap_or_else(|poison| poison.into_inner());
  append(Path::new(&path), line).map_err(|error| {
    Error::new(
      Span::call_site(),
      format!("WEB0_META_OUT {}: {}", Path::new(&path).display(), error),
    )
  })
}

/// Appends one complete line to `path`.
fn append(path: &Path, line: &str) -> io::Result<()> {
  let mut file = OpenOptions::new().create(true).append(true).open(path)?;
  writeln!(file, "{line}")
}

/// The record of a function with its signature: `fn`, the plugin, the Rust
/// name, `name:type` pairs, the return type, the docs, the flags and the name
/// the page imports.
pub fn fn_record(plugin: &str, spec: &FnSpec, fast: bool) -> syn::Result<()> {
  emit(&fn_line(plugin, spec, fast))
}

/// The line of a function, without writing it. The Rust name leads the record,
/// so a name-only record of a path merges with this one; the name of the page
/// follows the flags, where it may differ from the Rust one.
fn fn_line(plugin: &str, spec: &FnSpec, fast: bool) -> String {
  format!(
    "fn\t{}\t{}\t{}\t{}\t{}\t{}\t{}",
    escape(plugin),
    escape(&sig::js_ident(&spec.ident)),
    escape(&args_text(spec)),
    escape(&sig::type_text(&spec.ret)),
    escape(&spec.docs),
    flags_text(spec, fast),
    escape(&spec.js_name)
  )
}

/// The `name:type` pairs of the arguments of a signature.
fn args_text(spec: &FnSpec) -> String {
  spec
    .arg_li
    .iter()
    .map(|arg| format!("{}:{}", sig::js_ident(&arg.ident), sig::type_text(&arg.ty)))
    .collect::<Vec<_>>()
    .join(",")
}

/// The flags of a function: `async` and `fast`, comma separated.
fn flags_text(spec: &FnSpec, fast: bool) -> String {
  let mut flag_li = Vec::new();
  if spec.is_async {
    flag_li.push("async");
  }
  if fast {
    flag_li.push("fast");
  }
  flag_li.join(",")
}

/// The record of a function named by a path, whose signature the macro of the
/// list does not see: the Rust name alone, for a complete record to fill.
pub fn fn_name_record(plugin: &str, name: &str) -> syn::Result<()> {
  emit(&fn_name_line(plugin, name))
}

/// The name-only line of a function.
fn fn_name_line(plugin: &str, name: &str) -> String {
  format!("fn\t{}\t{}\t\t\t\t\t", escape(plugin), escape(name))
}

/// The record of a method of a resource: `method`, the plugin, the type, the
/// name, the receiver, `name:type` pairs, the return type, the docs and the
/// flags.
pub fn method_record(plugin: &str, type_name: &str, spec: &sig::MethodSpec) -> syn::Result<()> {
  emit(&method_line(plugin, type_name, spec))
}

/// The line of a method, without writing it.
fn method_line(plugin: &str, type_name: &str, spec: &sig::MethodSpec) -> String {
  let fn_spec = &spec.fn_spec;
  let receiver = match spec.receiver {
    Receiver::Shared => "&self",
    Receiver::Exclusive => "&mut self",
  };
  format!(
    "method\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}",
    escape(plugin),
    escape(type_name),
    escape(&fn_spec.js_name),
    escape(receiver),
    escape(&args_text(fn_spec)),
    escape(&sig::type_text(&fn_spec.ret)),
    escape(&fn_spec.docs),
    // A method answers at once: the flags are there for a later kind.
    flags_text(fn_spec, false)
  )
}

/// The record of a numeric constant the module exports: `const`, the plugin,
/// the name, the path without spaces, and the docs, which a path alone does
/// not have.
pub fn const_record(plugin: &str, path: &syn::Path) -> syn::Result<()> {
  emit(&const_line(plugin, path))
}

/// The line of a constant, without writing it.
fn const_line(plugin: &str, path: &syn::Path) -> String {
  let name = path
    .segments
    .last()
    .map(|segment| sig::js_ident(&segment.ident))
    .unwrap_or_default();
  // The path as the page writes it: `quote` spaces the tokens of a path out.
  let path_text = quote!(#path).to_string().replace(' ', "");
  format!(
    "const\t{}\t{}\t{}\t",
    escape(plugin),
    escape(&name),
    escape(&path_text)
  )
}

/// The record of a resource type: `resource`, the plugin, the Rust type name,
/// the name an error calls it by, and the docs.
pub fn resource_record(plugin: &str, ty: &str, type_name: &str, docs: &str) -> syn::Result<()> {
  emit(&resource_line(plugin, ty, type_name, docs))
}

/// The line of a resource, without writing it.
fn resource_line(plugin: &str, ty: &str, type_name: &str, docs: &str) -> String {
  format!(
    "resource\t{}\t{}\t{}\t{}",
    escape(plugin),
    escape(ty),
    escape(type_name),
    escape(docs)
  )
}

/// The record of a resource type named by a path or a struct whose attribute
/// the macro sees: the type alone, for a complete record to fill.
pub fn resource_name_record(plugin: &str, ty: &str) -> syn::Result<()> {
  emit(&resource_name_line(plugin, ty))
}

/// The name-only line of a resource.
fn resource_name_line(plugin: &str, ty: &str) -> String {
  format!("resource\t{}\t{}\t\t", escape(plugin), escape(ty))
}

/// The record of a struct that crosses as an object: `struct`, the type and
/// the docs. A derive knows no plugin: the builder attaches the type.
pub fn struct_record(ty: &str, docs: &str) -> syn::Result<()> {
  emit(&struct_line(ty, docs))
}

/// The line of a struct, without writing it.
fn struct_line(ty: &str, docs: &str) -> String {
  format!("struct\t\t{}\t{}", escape(ty), escape(docs))
}

/// The record of one field of such a struct: `field`, the type, the field
/// name, the JS property name, the type of the field and the docs.
pub fn field_record(
  ty: &str,
  name: &str,
  js_name: &str,
  field_ty: &syn::Type,
  docs: &str,
) -> syn::Result<()> {
  emit(&field_line(ty, name, js_name, field_ty, docs))
}

/// The line of a field, without writing it.
fn field_line(ty: &str, name: &str, js_name: &str, field_ty: &syn::Type, docs: &str) -> String {
  format!(
    "field\t\t{}\t{}\t{}\t{}\t{}",
    escape(ty),
    escape(name),
    escape(js_name),
    escape(&sig::type_text(field_ty)),
    escape(docs)
  )
}

/// A field of a record: no tab and no newline of its own.
fn escape(text: &str) -> String {
  text.replace(['\t', '\n', '\r'], " ")
}

#[cfg(test)]
mod test {
  use std::{env, fs, process};

  use super::{
    append, const_line, field_line, fn_line, fn_name_line, method_line, resource_line,
    resource_name_line, struct_line,
  };
  use crate::sig::{ExportAttr, FnSpec, MethodSpec};

  fn fn_of(item: syn::ItemFn, fast: bool) -> String {
    let spec = FnSpec::parse(&item, &ExportAttr::default()).expect("the signature");
    fn_line("math", &spec, fast)
  }

  #[test]
  fn a_function_record_carries_its_signature_and_docs() {
    let item: syn::ItemFn = syn::parse_quote! {
      /// Adds two numbers.
      fn add(a: u32, b: u32) -> u32 {
        a + b
      }
    };
    assert_eq!(
      fn_of(item, false),
      "fn\tmath\tadd\ta:u32,b:u32\tu32\tAdds two numbers.\t\tadd"
    );
  }

  #[test]
  fn a_function_record_carries_the_name_of_the_page() {
    let item: syn::ItemFn = syn::parse_quote! {
      /// Counts.
      fn count(n: u32) -> u32 {
        n
      }
    };
    let spec = FnSpec::parse(
      &item,
      &ExportAttr {
        js_name: Some("total".to_owned()),
        ..ExportAttr::default()
      },
    )
    .expect("the signature");
    assert_eq!(
      fn_line("math", &spec, false),
      "fn\tmath\tcount\tn:u32\tu32\tCounts.\t\ttotal"
    );
  }

  #[test]
  fn the_flags_of_a_function_follow_its_docs() {
    let item: syn::ItemFn = syn::parse_quote! {
      /// Waits.
      async fn later(ms: u32) -> u32 {
        ms
      }
    };
    assert_eq!(
      fn_of(item, false),
      "fn\tmath\tlater\tms:u32\tu32\tWaits.\tasync\tlater"
    );
    let item: syn::ItemFn = syn::parse_quote! {
      fn add(a: u32, b: u32) -> u32 {
        a + b
      }
    };
    assert_eq!(
      fn_of(item, true),
      "fn\tmath\tadd\ta:u32,b:u32\tu32\t\tfast\tadd"
    );
  }

  #[test]
  fn a_name_only_function_record_has_empty_fields() {
    assert_eq!(fn_name_line("math", "add"), "fn\tmath\tadd\t\t\t\t\t");
  }

  #[test]
  fn a_method_record_names_its_receiver() {
    let item: syn::ImplItemFn = syn::parse_quote! {
      /// Adds to the count.
      fn bump(&mut self, n: u32) -> u32 {
        n
      }
    };
    let spec = MethodSpec::parse(&item, &ExportAttr::default()).expect("the method");
    assert_eq!(
      method_line("math", "Counter", &spec),
      "method\tmath\tCounter\tbump\t&mut self\tn:u32\tu32\tAdds to the count.\t"
    );
  }

  #[test]
  fn a_resource_record_names_the_type_and_its_public_name() {
    assert_eq!(
      resource_line("doc", "Window", "window", "A window."),
      "resource\tdoc\tWindow\twindow\tA window."
    );
    assert_eq!(
      resource_name_line("doc", "Window"),
      "resource\tdoc\tWindow\t\t"
    );
  }

  #[test]
  fn a_struct_record_and_its_fields_describe_the_object() {
    assert_eq!(
      struct_line("Point", "A point."),
      "struct\t\tPoint\tA point."
    );
    assert_eq!(
      field_line("Point", "x", "x", &syn::parse_quote!(f64), "The x."),
      "field\t\tPoint\tx\tx\tf64\tThe x."
    );
    assert_eq!(
      field_line("Point", "y", "why", &syn::parse_quote!(Option<f64>), ""),
      "field\t\tPoint\ty\twhy\tOption<f64>\t"
    );
  }

  #[test]
  fn a_constant_path_loses_the_spaces_of_its_tokens() {
    assert_eq!(
      const_line("math", &syn::parse_quote!(math::MODE)),
      "const\tmath\tMODE\tmath::MODE\t"
    );
  }

  #[test]
  fn a_tab_of_a_field_becomes_a_space() {
    assert_eq!(
      field_line("T", "a\tb", "a\nb", &syn::parse_quote!(u32), "x\ry"),
      "field\t\tT\ta b\ta b\tu32\tx y"
    );
  }

  #[test]
  fn the_records_append_one_line_at_a_time() {
    let path = env::temp_dir().join(format!("web0_meta_{}.txt", process::id()));
    let _ = fs::remove_file(&path);
    append(&path, "fn\tmath\tadd\t\t\t\t").expect("the first record");
    append(&path, "const\tmath\tMODE\t3\t").expect("the second record");
    let text = fs::read_to_string(&path).expect("the records");
    assert_eq!(text, "fn\tmath\tadd\t\t\t\t\nconst\tmath\tMODE\t3\t\n");
    let _ = fs::remove_file(&path);
  }
}
