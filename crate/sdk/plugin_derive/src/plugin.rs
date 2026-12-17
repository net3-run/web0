//! The expansion of `#[plugin]`: the module stays as it is, and the export of
//! the plugin, the registration of its descriptors and the table of them join
//! it.

use std::ffi::CString;

use proc_macro2::{Span, TokenStream};
use quote::quote;
use syn::{
  AttrStyle, Attribute, Error, Expr, ExprArray, Ident, ImplItem, Item, ItemMod, LitCStr, Path,
  PathArguments, Type, parse::ParseStream,
};

use crate::{
  fast::fast_sig,
  meta, resource,
  sig::{self, FnSpec, MethodSpec},
};

/// The arguments of `#[plugin(...)]`.
pub struct PluginAttr {
  /// The name of the module `web0:<name>`.
  pub name: String,
  /// The functions to register, by path, where the module does not hold them.
  pub fn_li: Vec<Path>,
  /// The resource types to register, by the path of their type, where the module
  /// does not hold them.
  pub obj_li: Vec<Path>,
  /// The numeric constants the module exports, for the metadata of 0309.
  pub const_li: Vec<Path>,
  /// The functions of a context that comes up and one that goes away, where the
  /// plugin has state of its own to make and let go.
  pub context_created: Option<Path>,
  pub context_destroyed: Option<Path>,
}

/// Reads the arguments of the attribute: `name = "..."`, `fn_li = [...]`,
/// `obj_li = [...]`, `const_li = [...]`, and the two calls of the life of a
/// context.
pub fn parse_plugin_args(input: ParseStream) -> syn::Result<PluginAttr> {
  let mut name = None;
  let mut fn_li = Vec::new();
  let mut obj_li = Vec::new();
  let mut const_li = Vec::new();
  let mut context_created = None;
  let mut context_destroyed = None;
  while !input.is_empty() {
    let key: syn::Ident = input.parse()?;
    input.parse::<syn::Token![=]>()?;
    if key == "name" {
      name = Some(input.parse::<syn::LitStr>()?.value());
    } else if key == "fn_li" {
      fn_li = paths_of(input.parse::<ExprArray>()?)?;
    } else if key == "obj_li" {
      obj_li = paths_of(input.parse::<ExprArray>()?)?;
    } else if key == "const_li" {
      const_li = paths_of(input.parse::<ExprArray>()?)?;
    } else if key == "context_created" {
      context_created = Some(input.parse()?);
    } else if key == "context_destroyed" {
      context_destroyed = Some(input.parse()?);
    } else {
      return Err(Error::new(
        key.span(),
        "an argument of #[plugin] is name = \"...\", fn_li = [...], obj_li = [...], const_li = [...], context_created = path or context_destroyed = path",
      ));
    }
    if input.peek(syn::Token![,]) {
      input.parse::<syn::Token![,]>()?;
    }
  }
  let Some(name) = name else {
    return Err(Error::new(
      Span::call_site(),
      "#[plugin] takes a name: #[plugin(name = \"math\")]",
    ));
  };
  check_plugin_name(&name)?;
  Ok(PluginAttr {
    name,
    fn_li,
    obj_li,
    const_li,
    context_created,
    context_destroyed,
  })
}

/// The name of a plugin is the name of a module: the lower case, the digits
/// and the underscore, opening on a letter or an underscore.
fn check_plugin_name(name: &str) -> syn::Result<()> {
  let error = || {
    Error::new(
      Span::call_site(),
      "the name of a plugin is the lower case, the digits and the underscore, opening on a letter or an underscore",
    )
  };
  let mut bytes = name.bytes();
  let Some(first) = bytes.next() else {
    return Err(error());
  };
  if !(first.is_ascii_lowercase() || first == b'_') {
    return Err(error());
  }
  if !bytes.all(|byte| byte.is_ascii_lowercase() || byte.is_ascii_digit() || byte == b'_') {
    return Err(error());
  }
  Ok(())
}

/// The paths of `[a::b, c]`.
fn paths_of(array: ExprArray) -> syn::Result<Vec<Path>> {
  array
    .elems
    .into_iter()
    .map(|expr| match expr {
      Expr::Path(path) => Ok(path.path),
      other => Err(Error::new_spanned(
        other,
        "the list holds the paths of functions or constants",
      )),
    })
    .collect()
}

/// Expands `#[plugin]` over `item`. The attribute is not in `item.attrs`.
pub fn expand(attr: PluginAttr, item: ItemMod) -> syn::Result<TokenStream> {
  let PluginAttr {
    name,
    fn_li,
    obj_li,
    const_li,
    context_created,
    context_destroyed,
  } = attr;
  let name_cstr = LitCStr::new(
    &CString::new(name.as_str())
      .map_err(|_| Error::new(Span::call_site(), "a name has no zero"))?,
    Span::call_site(),
  );
  // The name is one of a module (0309), so it goes into an identifier as it
  // is: the shell of the static form is named after the plugin.
  let static_ident = Ident::new(&format!("web0_plugin_static_{name}"), Span::call_site());
  let ident = &item.ident;
  let mut desc_li = Vec::new();
  let mut export_name_li: Vec<(String, Span)> = Vec::new();
  // The methods of the resource impls of the module: the type and the
  // descriptor of one method (0308). The pairs are made inside the module, so
  // the type and the static resolve there.
  let mut method_ref_li: Vec<TokenStream> = Vec::new();
  let mut method_name_li: Vec<(String, String, Span)> = Vec::new();
  for entry in item.content.iter().flat_map(|(_, items)| items) {
    let Item::Impl(data) = entry else {
      continue;
    };
    let Some(type_ident) = impl_type_ident(&data.self_ty) else {
      continue;
    };
    let type_name = sig::js_ident(&type_ident);
    let outer = has_attr(&data.attrs, "export");
    for impl_item in &data.items {
      let ImplItem::Fn(method) = impl_item else {
        continue;
      };
      let Some(attr) = export_attr(&method.attrs) else {
        continue;
      };
      let export = sig::parse_export(attr)?;
      if export.skip {
        continue;
      }
      // A method the module exports needs the impl marked with `#[export]`: the
      // macros of the methods alone do not know the type they belong to.
      if !outer {
        return Err(Error::new_spanned(
          &method.sig.ident,
          "an impl of a resource that exports methods is marked with #[export]",
        ));
      }
      let spec = MethodSpec::parse(method, &export)?;
      if spec.fn_spec.is_async {
        return Err(Error::new_spanned(
          &method.sig.ident,
          "an async method takes no entry: a method answers at once",
        ));
      }
      if let Some((_, _, span)) = method_name_li.iter().find(|(other_type, other_name, _)| {
        *other_type == type_name && *other_name == spec.fn_spec.js_name
      }) {
        return Err(Error::new(
          *span,
          format!(
            "two methods of {type_name} are named \"{}\"",
            spec.fn_spec.js_name
          ),
        ));
      }
      method_name_li.push((
        type_name.clone(),
        spec.fn_spec.js_name.clone(),
        spec.fn_spec.ident.span(),
      ));
      meta::method_record(&name, &type_name, &spec)?;
      let desc = sig::method_desc_ident(&type_ident, &spec.fn_spec.ident);
      let self_ty = &data.self_ty;
      method_ref_li.push(quote!((
        <#self_ty as ::web0_plugin::Resource>::DESC.type_id as usize,
        &#desc
      )));
    }
  }
  // A module of `fn_li` registers the functions the list names, and the
  // functions of the module itself stay unregistered: their descriptors would
  // be a metadata record of a name the page cannot import.
  if !fn_li.is_empty() {
    for entry in item.content.iter().flat_map(|(_, items)| items) {
      let Item::Fn(function) = entry else {
        continue;
      };
      let Some(attr) = export_attr(&function.attrs) else {
        continue;
      };
      if sig::parse_export(attr)?.skip {
        continue;
      }
      return Err(Error::new_spanned(
        &function.sig.ident,
        "a plugin with fn_li registers no #[export] function of its module: name the function in fn_li, or drop the list",
      ));
    }
  }
  let desc_ref_li = if fn_li.is_empty() {
    // The functions live in the module, each with its `#[export]`; that
    // attribute expands after this one, so the descriptors are only named.
    for entry in item.content.iter().flat_map(|(_, items)| items) {
      let Item::Fn(function) = entry else {
        continue;
      };
      let Some(attr) = export_attr(&function.attrs) else {
        continue;
      };
      let export = sig::parse_export(attr)?;
      if export.skip {
        continue;
      }
      let spec = FnSpec::parse(function, &export)?;
      // Two functions the page imports by the same name, or two descriptors whose
      // statics land on the same identifier, are no module of a plugin.
      if let Some((_, span)) = export_name_li
        .iter()
        .find(|(other, _)| *other == spec.js_name)
      {
        return Err(Error::new(
          *span,
          format!("two functions of the plugin are named \"{}\"", spec.js_name),
        ));
      }
      let desc = sig::desc_ident(&spec.ident);
      if let Some(other) = desc_li.iter().find(|other: &&syn::Ident| **other == desc) {
        return Err(Error::new(
          desc.span(),
          format!(
            "the descriptors of {} and {} land on one name: rename one",
            other, spec.ident
          ),
        ));
      }
      export_name_li.push((spec.js_name.clone(), spec.ident.span()));
      // The flags are the ones of the record `#[export]` writes for the same
      // function, so the builder drops one of the two.
      meta::fn_record(&name, &spec, export.fast || fast_sig(&spec).is_ok())?;
      desc_li.push(desc);
    }
    desc_li
      .iter()
      .map(|desc| quote!(#ident::#desc))
      .collect::<Vec<_>>()
  } else {
    // `math::add` is the function; its descriptor, made by `#[export]`, is
    // beside it. The record names the Rust function alone: the record of the
    // `#[export]` names the same Rust name with the signature and the name of
    // the page, and the builder merges the two.
    for path in &fn_li {
      let Some(last) = path.segments.last() else {
        return Err(Error::new_spanned(path, "a path names a function"));
      };
      meta::fn_name_record(&name, &sig::js_ident(&last.ident))?;
    }
    fn_li
      .iter()
      .map(|path| {
        let mut path = path.clone();
        if let Some(last) = path.segments.last_mut() {
          last.ident = sig::desc_ident(&last.ident);
          last.arguments = PathArguments::None;
        }
        quote!(#path)
      })
      .collect::<Vec<_>>()
  };
  // The resource types: the ones the module holds, by the `#[resource]` of the
  // struct, and the ones `obj_li` names, by the path of their type. A type the
  // module holds and `obj_li` names is registered once, by the path.
  let mut obj_ref_li: Vec<TokenStream> = Vec::new();
  let mut obj_desc_li: Vec<syn::Ident> = Vec::new();
  for entry in item.content.iter().flat_map(|(_, items)| items) {
    let Item::Struct(data) = entry else {
      continue;
    };
    if !has_attr(&data.attrs, "resource") {
      continue;
    }
    meta::resource_name_record(&name, &sig::js_ident(&data.ident))?;
    // The path of `obj_li` names the type itself: a type in the module and in
    // the list is one type, not two registrations.
    if obj_li.iter().any(|path| {
      path
        .segments
        .last()
        .is_some_and(|segment| segment.ident == data.ident)
    }) {
      continue;
    }
    let desc = resource::desc_ident(&data.ident);
    if let Some(other) = obj_desc_li
      .iter()
      .find(|other: &&syn::Ident| **other == desc)
    {
      return Err(Error::new(
        desc.span(),
        format!(
          "the descriptors of {} and {} land on one name: rename one",
          other, data.ident
        ),
      ));
    }
    obj_desc_li.push(desc.clone());
    obj_ref_li.push(quote!(#ident::#desc));
  }
  for path in &obj_li {
    if path.segments.last().is_none() {
      return Err(Error::new_spanned(path, "a path names a type"));
    }
    if let Some(last) = path.segments.last() {
      meta::resource_name_record(&name, &sig::js_ident(&last.ident))?;
    }
    let mut path = path.clone();
    if let Some(last) = path.segments.last_mut() {
      last.ident = resource::desc_ident(&last.ident);
      last.arguments = PathArguments::None;
    }
    obj_ref_li.push(quote!(#path));
  }
  for path in &const_li {
    meta::const_record(&name, path)?;
  }
  // The constants are metadata for the page; counting each as used keeps it
  // out of the dead-code warning of the crate.
  let const_touch_li = const_li.iter().map(|path| {
    quote! {
      const _: fn() = || {
        let _ = #path;
      };
    }
  });
  let context_created = context_created.as_ref().map_or_else(
    || quote!(::core::option::Option::None),
    |path| quote!(::core::option::Option::Some(#path)),
  );
  let context_destroyed = context_destroyed.as_ref().map_or_else(
    || quote!(::core::option::Option::None),
    |path| quote!(::core::option::Option::Some(#path)),
  );
  // syn folds the inner attributes of a module into `attrs` beside the outer
  // ones: printing them all before `mod` would move `#![...]` out of the
  // module, and it would attach to the file or refuse to compile.
  let outer_li = item
    .attrs
    .iter()
    .filter(|attr| matches!(attr.style, AttrStyle::Outer));
  let inner_li = item
    .attrs
    .iter()
    .filter(|attr| matches!(attr.style, AttrStyle::Inner(_)));
  let vis = &item.vis;
  // The methods are read at runtime: a static of raw integers and statics is
  // no const, and the type id comes of a static of the type.
  let method_len = method_ref_li.len();
  let method_li = quote! {
    /// The methods of the resources of the module: the `type_id` of the type
    /// and the descriptor of one method (0308).
    #[doc(hidden)]
    pub fn __web0_method_li(
    ) -> [(usize, &'static ::web0_plugin::raw::FnDesc); #method_len] {
      [#(#method_ref_li),*]
    }
  };
  let has_content = item.content.is_some();
  let module = match &item.content {
    Some((_, items)) => quote! {
      #(#outer_li)* #vis mod #ident { #(#inner_li)* #(#items)* #method_li }
    },
    None => quote!(#(#outer_li)* #vis mod #ident;),
  };
  let method_arg = if has_content {
    quote!(&#ident::__web0_method_li())
  } else {
    quote!(&[])
  };
  Ok(quote! {
    #module

    #(#const_touch_li)*

    #[doc(hidden)]
    static __WEB0_FN_LI: &[&::web0_plugin::raw::FnDesc] =
      &[#(&#desc_ref_li),*];
    #[doc(hidden)]
    static __WEB0_OBJ_LI: &[&::web0_plugin::raw::ObjDesc] =
      &[#(&#obj_ref_li),*];

    unsafe extern "C" fn __web0_register(
      host: *const ::web0_plugin::raw::Host,
    ) -> ::web0_plugin::raw::Status {
      unsafe {
        ::web0_plugin::entry::register(
          host,
          __WEB0_FN_LI,
          __WEB0_OBJ_LI,
          #method_arg,
        )
      }
    }

    // The one symbol the host loads: the table of the plugin, its name, the
    // registration of its functions, and the calls of the life of a context.
    #[unsafe(no_mangle)]
    pub unsafe extern "C" fn web0_plugin_main(
      host: *const ::web0_plugin::raw::Host,
      out: *mut ::web0_plugin::raw::Plugin,
    ) -> ::web0_plugin::raw::Status {
      unsafe {
        ::web0_plugin::entry::main(
          host,
          out,
          #name_cstr,
          __web0_register,
          #context_created,
          #context_destroyed,
        )
      }
    }

    // The shell a static host links (1401), beside the one the loader of a
    // library finds: the same table with another name, so a host of either
    // shape calls one `web0_plugin_main`. It is exported on every crate that
    // takes the macro, without a cfg of the crate the macro lands in — the
    // cfg reads the features there, which the macro cannot name, and a crate
    // that declares none takes the warning of the unexpected cfg at the
    // invocation, where no allow of the expansion reaches. The loader of a
    // library never asks for the name, so the extra export rides idle.
    #[unsafe(no_mangle)]
    pub unsafe extern "C" fn #static_ident(
      host: *const ::web0_plugin::raw::Host,
      out: *mut ::web0_plugin::raw::Plugin,
    ) -> ::web0_plugin::raw::Status {
      unsafe { web0_plugin_main(host, out) }
    }
  })
}

/// The identifier of the type an impl is of, where it names one.
fn impl_type_ident(ty: &syn::Type) -> Option<syn::Ident> {
  let Type::Path(path) = ty else {
    return None;
  };
  if path.qself.is_some() {
    return None;
  }
  path
    .path
    .segments
    .last()
    .map(|segment| segment.ident.clone())
}

/// The attribute `name` of an item, where it has one.
fn has_attr(attrs: &[Attribute], name: &str) -> bool {
  attrs.iter().any(|attr| {
    attr
      .path()
      .segments
      .last()
      .is_some_and(|segment| segment.ident == name)
  })
}

/// The `#[export]` of a function, where it has one.
fn export_attr(attrs: &[Attribute]) -> Option<&Attribute> {
  attrs.iter().find(|attr| {
    attr
      .path()
      .segments
      .last()
      .is_some_and(|s| s.ident == "export")
  })
}
