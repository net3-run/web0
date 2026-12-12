//! The expansion of `#[resource]`: the struct stays, and the implementation of
//! the `Resource` trait, the descriptor of the type and its drop join it.

use proc_macro2::{Span, TokenStream};
use quote::{format_ident, quote};
use syn::{Error, ItemStruct, LitByteStr, LitStr, Path, parse::ParseStream};

use crate::{meta, sig};

/// The arguments of `#[resource(...)]`.
#[derive(Default)]
pub struct ResourceAttr {
  /// The function that reports the bytes a value holds outside the heap of
  /// Rust, where the type has one.
  pub external_size: Option<Path>,
  /// The name of the type as an error names it, where it is not the Rust one.
  pub type_name: Option<String>,
}

/// Reads the arguments of the attribute: `external_size = path::to::f` and
/// `type_name = "..."`.
pub fn parse_args(input: ParseStream) -> syn::Result<ResourceAttr> {
  let mut out = ResourceAttr::default();
  while !input.is_empty() {
    let key: syn::Ident = input.parse()?;
    input.parse::<syn::Token![=]>()?;
    if key == "external_size" {
      out.external_size = Some(input.parse()?);
    } else if key == "type_name" {
      out.type_name = Some(input.parse::<LitStr>()?.value());
    } else {
      return Err(Error::new(
        key.span(),
        "an argument of #[resource] is external_size = path or type_name = \"...\"",
      ));
    }
    if input.peek(syn::Token![,]) {
      input.parse::<syn::Token![,]>()?;
    }
  }
  Ok(out)
}

/// The identifier of the descriptor a `#[resource]` type generates.
pub fn desc_ident(ident: &syn::Ident) -> syn::Ident {
  format_ident!("__WEB0_OBJ_{}", sig::js_ident(ident).to_uppercase())
}

/// The static that names the type in the process.
fn type_ident(ident: &syn::Ident) -> syn::Ident {
  format_ident!("__WEB0_TYPE_{}", sig::js_ident(ident).to_uppercase())
}

/// Expands `#[resource]` over `item`. The attribute is not in `item.attrs`.
pub fn expand(item: ItemStruct, attr: &ResourceAttr) -> syn::Result<TokenStream> {
  if !item.generics.params.is_empty() {
    return Err(Error::new_spanned(
      &item.generics,
      "a resource of a plugin takes no type parameters",
    ));
  }
  let name = &item.ident;
  let type_name = attr.type_name.clone().unwrap_or_else(|| name.to_string());
  // A resource the `#[plugin]` module registered has a record with the plugin
  // from there; this one carries the docs and the name an error uses.
  meta::resource_record(
    "",
    &sig::js_ident(name),
    &type_name,
    &sig::docs_of(&item.attrs),
  )?;
  let type_name_lit = LitStr::new(&type_name, Span::call_site());
  let name_bytes = LitByteStr::new(format!("{type_name}\0").as_bytes(), Span::call_site());
  let desc = desc_ident(name);
  let mark = type_ident(name);
  let name_static = format_ident!("__WEB0_OBJ_NAME_{}", sig::js_ident(name).to_uppercase());
  let drop = format_ident!("__web0_drop_{}", sig::js_ident(name).to_lowercase());
  let external_size = attr
    .external_size
    .as_ref()
    .map_or_else(|| quote!(0), |path| quote!(#path(self)));
  Ok(quote! {
    #item

    /// The address of this static names the type in the process.
    #[doc(hidden)]
    pub static #mark: u8 = 0;
    #[doc(hidden)]
    pub static #name_static: &[u8] = #name_bytes;

    /// The drop of a box of the type: the host calls it once, on the thread of
    /// the context, and no call of the host runs in it. A panic of the drop
    /// stays inside the guard: it must not unwind across the ABI.
    ///
    /// # Safety
    ///
    /// The host passes a box the plugin made of this type, and drops it once.
    #[doc(hidden)]
    pub unsafe extern "C" fn #drop(obj: *mut ::core::ffi::c_void) {
      if obj.is_null() {
        return;
      }
      let _ = ::web0_plugin::entry::guarded(|| unsafe {
        ::core::mem::drop(::std::boxed::Box::from_raw(obj.cast::<#name>()))
      });
    }

    /// The type, as the registration hands it over.
    #[doc(hidden)]
    pub static #desc: ::web0_plugin::raw::ObjDesc = ::web0_plugin::raw::ObjDesc {
      abi_version: ::web0_plugin::raw::ABI_VERSION,
      struct_size: ::core::mem::size_of::<::web0_plugin::raw::ObjDesc>() as u32,
      type_id: &#mark as *const u8 as *const ::core::ffi::c_void,
      type_name: #name_static.as_ptr().cast::<::core::ffi::c_char>(),
      drop: ::core::option::Option::Some(#drop),
    };

    impl ::web0_plugin::Resource for #name {
      const DESC: &'static ::web0_plugin::raw::ObjDesc = &#desc;
      const TYPE_NAME: &'static str = #type_name_lit;

      fn external_size(&self) -> usize {
        #external_size
      }
    }
  })
}
