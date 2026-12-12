//! Proc macros of the web0 plugin SDK: they turn plain Rust functions and
//! structs into plugin entries callable from JavaScript.

use proc_macro::TokenStream;
use syn::{DeriveInput, Error, Item, ItemMod, parse::Parser, parse_macro_input};

mod export;
mod fast;
mod field;
mod meta;
mod plugin;
mod resource;
mod sig;

/// Exports one function to JavaScript, or the methods of one resource: the
/// entry reads the slots the host filled, calls the function and writes the
/// value back.
///
/// `#[export]`, `#[export(js_name = "...")]`, `#[export(fast)]` (the signature
/// must be one a fast entry can take, 0307) and `#[export(skip)]`.
/// `#[export] impl T` exports each method of the impl that carries an
/// `#[export]` of its own (0308); the receiver of a method is `&self` or
/// `&mut self`.
#[proc_macro_attribute]
pub fn export(attr: TokenStream, item: TokenStream) -> TokenStream {
  let attr = match Parser::parse(sig::parse_export_args, attr) {
    Ok(attr) => attr,
    Err(error) => return error.to_compile_error().into(),
  };
  let item = parse_macro_input!(item as Item);
  let expanded = match item {
    Item::Fn(function) => export::expand(function, &attr),
    Item::Impl(data) => export::expand_impl(data, &attr),
    other => Err(Error::new_spanned(
      other,
      "an #[export] item is a function or an impl of a resource",
    )),
  };
  expanded.unwrap_or_else(Error::into_compile_error).into()
}

/// Names the plugin, its functions and the one export the host loads.
///
/// `#[plugin(name = "math")] mod api { ... }` registers every `#[export]`
/// function of the module. `#[plugin(name = "math", fn_li = [math::add],
/// const_li = [math::MODE])] mod api;` registers functions written elsewhere
/// and names the constants the metadata carries.
#[proc_macro_attribute]
pub fn plugin(attr: TokenStream, item: TokenStream) -> TokenStream {
  let attr = match Parser::parse(plugin::parse_plugin_args, attr) {
    Ok(attr) => attr,
    Err(error) => return error.to_compile_error().into(),
  };
  let item = parse_macro_input!(item as ItemMod);
  plugin::expand(attr, item)
    .unwrap_or_else(Error::into_compile_error)
    .into()
}

/// A type whose value the plugin hands to JS, which drops it at the end of the
/// life of the wrapper: the implementation of `Resource`, the descriptor of the
/// type and its drop.
///
/// `#[resource]`, `#[resource(external_size = path::to::f)]` and
/// `#[resource(type_name = "...")]`.
#[proc_macro_attribute]
pub fn resource(attr: TokenStream, item: TokenStream) -> TokenStream {
  let attr = match Parser::parse(resource::parse_args, attr) {
    Ok(attr) => attr,
    Err(error) => return error.to_compile_error().into(),
  };
  let item = parse_macro_input!(item as syn::ItemStruct);
  resource::expand(item, &attr)
    .unwrap_or_else(Error::into_compile_error)
    .into()
}

/// Reads a struct from the object the host passes: every field is a property
/// named by the field, or by `#[web0(js_name = "...")]`.
#[proc_macro_derive(FromJs, attributes(web0))]
pub fn from_js(item: TokenStream) -> TokenStream {
  let input = parse_macro_input!(item as DeriveInput);
  field::from_js(&input)
    .unwrap_or_else(Error::into_compile_error)
    .into()
}

/// Writes a struct as an object of the host: every field is a property named by
/// the field, or by `#[web0(js_name = "...")]`.
#[proc_macro_derive(ToJs, attributes(web0))]
pub fn to_js(item: TokenStream) -> TokenStream {
  let input = parse_macro_input!(item as DeriveInput);
  field::to_js(&input)
    .unwrap_or_else(Error::into_compile_error)
    .into()
}
