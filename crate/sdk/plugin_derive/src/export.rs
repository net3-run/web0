//! The expansion of `#[export]`: the function stays, and a wrapper entry, its
//! descriptor and the static the registration refers to join it. An `impl` of a
//! resource expands the same way for each method it marks.

use proc_macro2::Span;
use quote::{format_ident, quote};
use syn::{Attribute, Error, ImplItem, ItemFn, ItemImpl, LitByteStr, LitStr, Type};

use crate::{
  fast::{entry_ptr, fast_sig, tokens},
  meta,
  sig::{self, ExportAttr, FnSpec, MethodSpec, Receiver},
};

/// Expands one `#[export]` function. The attribute is not in `item.attrs`.
pub fn expand(item: ItemFn, attr: &ExportAttr) -> syn::Result<proc_macro2::TokenStream> {
  // A skipped function is not exported at all, and a fast entry of it would be
  // an assertion about an entry that never exists.
  if attr.skip && attr.fast {
    return Err(Error::new_spanned(
      &item.sig.ident,
      "a skipped function takes no fast entry: it is not registered",
    ));
  }
  if attr.skip {
    // The function stays for the plugin alone; counting it as used keeps a
    // skipped function out of the dead-code warning of the crate.
    let name = &item.sig.ident;
    return Ok(quote! {
      const _: fn() = || {
        let _ = #name;
      };
      #item
    });
  }
  let spec = FnSpec::parse(&item, attr)?;
  // A reference is a borrow of a resource, or the bytes of a string or a slice: a
  // reference to a scalar is no signature of a plugin, and says so here rather
  // than at the trait of the resource.
  for arg in &spec.arg_li {
    if let Some((inner, _)) = sig::resource_ref(&arg.ty)
      && sig::is_scalar(inner)
    {
      return Err(Error::new_spanned(
        &arg.ty,
        "a plugin borrows a resource, not a scalar: pass it by value",
      ));
    }
  }
  // The fast entry of 0307, where the signature allows one: a plain `#[export]`
  // takes it as it comes, and `#[export(fast)]` makes the reason it does not a
  // compile error.
  let fast = fast_sig(&spec);
  if attr.fast
    && let Err(reason) = fast
  {
    return Err(Error::new_spanned(
      &item.sig.ident,
      format!("the function takes no fast entry: {reason}"),
    ));
  }
  let fast_plan = fast.ok();
  let name = &spec.ident;
  let js_name = &spec.js_name;
  // The signature of a function named by `fn_li` is only known here: the
  // record carries the Rust name and no plugin, and the builder attaches it to
  // the plugin whose name-only record names the same function. A function
  // inside `#[plugin]` writes its record twice, and the builder drops the
  // duplicate.
  meta::fn_record("", &spec, attr.fast || fast_plan.is_some())?;
  let js_name_lit = LitStr::new(js_name, Span::call_site());
  let desc = sig::desc_ident(name);
  let entry = format_ident!("__web0_entry_{}", sig::js_ident(name));
  let name_static = format_ident!("__WEB0_NAME_{}", upper(name));
  let tag_static = format_ident!("__WEB0_TAG_{}", upper(name));
  let arg_name_static = format_ident!("__WEB0_ARG_NAME_{}", upper(name));
  let name_bytes = LitByteStr::new(format!("{js_name}\0").as_bytes(), Span::call_site());
  let tag_li = spec.arg_li.iter().map(|arg| {
    let ty = &arg.ty;
    if sig::resource_ref(ty).is_some() {
      quote!(::web0_plugin::raw::TAG_RES)
    } else {
      quote!(<#ty as ::web0_plugin::JsType>::TAG)
    }
  });
  let name_li = spec.arg_li.iter().map(|arg| {
    let text = format!("{}\0", sig::js_ident(&arg.ident));
    let lit = LitByteStr::new(text.as_bytes(), Span::call_site());
    quote!(#lit.as_ptr().cast::<::core::ffi::c_char>())
  });
  let argc = spec.arg_li.len();
  let ret = &spec.ret;
  // The last parameter takes the arguments the signature does not name.
  let rest_at = spec
    .arg_li
    .last()
    .filter(|arg| sig::is_rest(&arg.ty))
    .map(|_| argc - 1);
  let bind_li = spec.arg_li.iter().enumerate().map(|(at, arg)| {
    let ident = &arg.ident;
    let ty = &arg.ty;
    let arg_name = LitStr::new(&sig::js_ident(ident), Span::call_site());
    if Some(at) == rest_at {
      if is_vec(ty) {
        quote!(let #ident: #ty = arg.rest(#at);)
      } else {
        quote!(let #ident: #ty = ::web0_plugin::Rest(arg.rest(#at));)
      }
    } else if let Some((inner, mutable)) = sig::resource_ref(ty) {
      // The host lends the value for the call, and gives the borrow back when
      // the entry returns, a call that throws too.
      let borrow = format_ident!("__web0_borrow_{}", sig::js_ident(ident));
      if mutable {
        quote! {
          let mut #borrow = arg.borrow_mut::<#inner>(#at, #arg_name)?;
          let #ident: #ty = &mut *#borrow;
        }
      } else {
        quote! {
          let #borrow = arg.borrow::<#inner>(#at, #arg_name)?;
          let #ident: #ty = &*#borrow;
        }
      }
    } else {
      quote!(let #ident: #ty = arg.get(#at, #arg_name)?;)
    }
  });
  let arg_li = spec.arg_li.iter().map(|arg| &arg.ident);
  // The env of the call is the first parameter, and none of the arguments.
  let env_li = spec.env.map(|by_value| {
    if by_value {
      quote!(*env,)
    } else {
      quote!(env,)
    }
  });
  let call_expr = quote!(#name(#env_li #(#arg_li),*));
  let call = if spec.returns_result {
    quote!(let value = #call_expr?;)
  } else {
    quote!(let value = #call_expr;)
  };
  // An async function answers a future: the wrapper makes it here, where the
  // arguments of the call live, and the host polls it (0306). The future is
  // static, so an argument of the call, an env, a buffer or a value, cannot
  // cross an await.
  let call = if spec.is_async {
    let to_future = if spec.returns_result {
      quote!(::web0_plugin::async_::to_slot_result)
    } else {
      quote!(::web0_plugin::async_::to_slot)
    };
    quote! {
      let future = #call_expr;
      #to_future(future)
    }
  } else {
    quote! {
      #call
      unsafe { ::web0_plugin::ToJs::to_slot(&value, env) }
    }
  };
  let ret_tag = if spec.is_async {
    quote!(::web0_plugin::raw::TAG_FUTURE)
  } else {
    quote!(<#ret as ::web0_plugin::JsType>::TAG)
  };
  // The fast entry of the signature, and its address in the tail of the
  // descriptor: the tags of it tell the host what the entry takes.
  let fast_tokens = fast_plan
    .as_ref()
    .map(|plan| tokens(&spec, plan))
    .unwrap_or_default();
  let fast_ptr = fast_plan.as_ref().map_or_else(
    || entry_ptr(None),
    |plan| {
      let fast_ident = format_ident!("__web0_fast_{}", sig::js_ident(name));
      entry_ptr(Some((plan, &fast_ident)))
    },
  );
  Ok(quote! {
    #item

    #[doc(hidden)]
    static #name_static: &[u8] = #name_bytes;
    #[doc(hidden)]
    static #tag_static: [::web0_plugin::raw::Tag; #argc] = [#(#tag_li),*];
    #[doc(hidden)]
    static #arg_name_static: ::web0_plugin::NameLi<#argc> =
      unsafe { ::web0_plugin::NameLi::new([#(#name_li),*]) };

    /// The entry of the function: the host fills the slots, the wrapper reads
    /// them, calls the function and writes the value back.
    ///
    /// # Safety
    ///
    /// The host passes the env and the slots of one call.
    #[doc(hidden)]
    pub unsafe extern "C" fn #entry(
      env: *mut ::web0_plugin::raw::Env,
      arg_li: *const ::web0_plugin::raw::Slot,
      argc: u32,
      ret: *mut ::web0_plugin::raw::Slot,
    ) -> ::web0_plugin::raw::Status {
      unsafe {
        ::web0_plugin::entry::run(env, arg_li, argc, ret, #js_name_lit, |env, arg| {
          #(#bind_li)*
          #call
        })
      }
    }

    #fast_tokens

    /// The descriptor of the function, as the registration hands it over.
    #[doc(hidden)]
    pub static #desc: ::web0_plugin::raw::FnDesc = ::web0_plugin::raw::FnDesc {
      abi_version: ::web0_plugin::raw::ABI_VERSION,
      struct_size: ::core::mem::size_of::<::web0_plugin::raw::FnDesc>() as u32,
      name: #name_static.as_ptr().cast(),
      arg_tag_li: #tag_static.as_ptr(),
      argc: #tag_static.len() as u32,
      ret_tag: #ret_tag,
      entry: ::core::option::Option::Some(#entry),
      arg_name_li: #arg_name_static.as_ptr(),
      fast_entry: #fast_ptr,
    };
  })
}

fn upper(ident: &syn::Ident) -> String {
  sig::js_ident(ident).to_uppercase()
}

/// Expands one `#[export]` impl of a resource: every method it marks becomes an
/// entry, and the methods stay the ones of the type. The attribute is not in
/// `item.attrs`.
pub fn expand_impl(mut item: ItemImpl, attr: &ExportAttr) -> syn::Result<proc_macro2::TokenStream> {
  if attr.skip {
    for impl_item in &mut item.items {
      if let ImplItem::Fn(method) = impl_item {
        take_export_attr(&mut method.attrs);
      }
    }
    return Ok(quote!(#item));
  }
  if attr.js_name.is_some() {
    return Err(Error::new_spanned(
      &item.self_ty,
      "an impl of a resource takes no name: each method names itself",
    ));
  }
  if attr.fast {
    return Err(Error::new_spanned(
      &item.self_ty,
      "a method of a resource takes no fast entry",
    ));
  }
  if let Some((path, _)) = &item.trait_ {
    return Err(Error::new_spanned(
      path,
      "an #[export] impl is of the resource itself, not of a trait",
    ));
  }
  if !item.generics.params.is_empty() {
    return Err(Error::new_spanned(
      &item.generics,
      "a resource of a plugin takes no type parameters",
    ));
  }
  let self_ty = (*item.self_ty).clone();
  let Some(type_ident) = type_ident(&self_ty) else {
    return Err(Error::new_spanned(
      &self_ty,
      "an #[export] impl is of a named resource type",
    ));
  };
  let mut method_li: Vec<MethodSpec> = Vec::new();
  let mut name_li: Vec<(String, Span)> = Vec::new();
  for impl_item in &mut item.items {
    let ImplItem::Fn(method) = impl_item else {
      continue;
    };
    let Some(export_attr) = take_export_attr(&mut method.attrs) else {
      continue;
    };
    let export = sig::parse_export(&export_attr)?;
    if export.skip {
      continue;
    }
    let spec = MethodSpec::parse(method, &export)?;
    if spec.fn_spec.is_async {
      return Err(Error::new_spanned(
        &method.sig.ident,
        "an async method takes no entry: a method answers at once",
      ));
    }
    if export.fast {
      return Err(Error::new_spanned(
        &method.sig.ident,
        "a method of a resource takes no fast entry",
      ));
    }
    // A reference is a borrow of a resource, or the bytes of a string or a
    // slice: a reference to a scalar is no signature of a plugin.
    for arg in &spec.fn_spec.arg_li {
      if let Some((inner, _)) = sig::resource_ref(&arg.ty)
        && sig::is_scalar(inner)
      {
        return Err(Error::new_spanned(
          &arg.ty,
          "a plugin borrows a resource, not a scalar: pass it by value",
        ));
      }
    }
    // Two methods of one type under one name of the page are no type, and two
    // descriptors whose statics land on one identifier are no expansion.
    let desc = sig::method_desc_ident(&type_ident, &spec.fn_spec.ident);
    if let Some((_, span)) = name_li
      .iter()
      .find(|(other, _)| *other == spec.fn_spec.js_name)
    {
      return Err(Error::new(
        *span,
        format!(
          "two methods of {} are named \"{}\"",
          sig::js_ident(&type_ident),
          spec.fn_spec.js_name
        ),
      ));
    }
    if let Some(other) = method_li
      .iter()
      .find(|other| sig::method_desc_ident(&type_ident, &other.fn_spec.ident) == desc)
    {
      return Err(Error::new(
        desc.span(),
        format!(
          "the descriptors of {} and {} land on one name: rename one",
          other.fn_spec.ident, spec.fn_spec.ident
        ),
      ));
    }
    name_li.push((spec.fn_spec.js_name.clone(), spec.fn_spec.ident.span()));
    // A method of an impl outside the module of `#[plugin]` is only known
    // here: the builder attaches the record to the one plugin.
    meta::method_record("", &sig::js_ident(&type_ident), &spec)?;
    method_li.push(spec);
  }
  if method_li.is_empty() {
    return Err(Error::new_spanned(
      &self_ty,
      "an #[export] impl marks the methods it exports with #[export]",
    ));
  }
  let generated = method_li
    .iter()
    .map(|spec| method_tokens(&self_ty, &type_ident, spec))
    .collect::<Vec<_>>();
  Ok(quote! {
    /// The type of the methods is a resource the plugin hands to JS.
    const _: fn() = || {
      fn check<T: ::web0_plugin::Resource>() {}
      check::<#self_ty>();
    };

    #item

    #(#generated)*
  })
}

/// The tokens of one method of a resource: the entry, its static name, the tags
/// and the names of the arguments, and the descriptor the registration hands
/// over. The first argument of the entry is the receiver.
fn method_tokens(
  self_ty: &Type,
  type_ident: &syn::Ident,
  spec: &MethodSpec,
) -> proc_macro2::TokenStream {
  let fn_spec = &spec.fn_spec;
  let name = &fn_spec.ident;
  let js_name = &fn_spec.js_name;
  let js_name_lit = LitStr::new(js_name, Span::call_site());
  let entry = sig::method_entry_ident(type_ident, name);
  let desc = sig::method_desc_ident(type_ident, name);
  let tail = format!("{}_{}", upper(type_ident), upper(name));
  let name_static = format_ident!("__WEB0_METHOD_NAME_{tail}");
  let tag_static = format_ident!("__WEB0_METHOD_TAG_{tail}");
  let arg_name_static = format_ident!("__WEB0_METHOD_ARG_NAME_{tail}");
  let name_bytes = LitByteStr::new(format!("{js_name}\0").as_bytes(), Span::call_site());
  // The receiver, then the arguments the descriptor declares.
  let tag_li = fn_spec.arg_li.iter().map(|arg| {
    let ty = &arg.ty;
    if sig::resource_ref(ty).is_some() {
      quote!(::web0_plugin::raw::TAG_RES)
    } else {
      quote!(<#ty as ::web0_plugin::JsType>::TAG)
    }
  });
  let name_li = fn_spec.arg_li.iter().map(|arg| {
    let text = format!("{}\0", sig::js_ident(&arg.ident));
    let lit = LitByteStr::new(text.as_bytes(), Span::call_site());
    quote!(#lit.as_ptr().cast::<::core::ffi::c_char>())
  });
  let argc = fn_spec.arg_li.len() + 1;
  let ret = &fn_spec.ret;
  // The rest of the arguments is the last declared one, whose slot sits behind
  // the receiver.
  let rest_at = fn_spec
    .arg_li
    .last()
    .filter(|arg| sig::is_rest(&arg.ty))
    .map(|_| fn_spec.arg_li.len());
  // The arguments of the call are the slots after the receiver.
  let bind_li = fn_spec.arg_li.iter().enumerate().map(|(at, arg)| {
    let ident = &arg.ident;
    let ty = &arg.ty;
    let arg_name = LitStr::new(&sig::js_ident(ident), Span::call_site());
    let slot_at = at + 1;
    if Some(slot_at) == rest_at {
      if is_vec(ty) {
        quote!(let #ident: #ty = arg.rest(#slot_at);)
      } else {
        quote!(let #ident: #ty = ::web0_plugin::Rest(arg.rest(#slot_at));)
      }
    } else if let Some((inner, mutable)) = sig::resource_ref(ty) {
      let borrow = format_ident!("__web0_borrow_{}", sig::js_ident(ident));
      if mutable {
        quote! {
          let mut #borrow = arg.borrow_mut::<#inner>(#slot_at, #arg_name)?;
          let #ident: #ty = &mut *#borrow;
        }
      } else {
        quote! {
          let #borrow = arg.borrow::<#inner>(#slot_at, #arg_name)?;
          let #ident: #ty = &*#borrow;
        }
      }
    } else {
      quote!(let #ident: #ty = arg.get(#slot_at, #arg_name)?;)
    }
  });
  let receiver = match spec.receiver {
    Receiver::Shared => quote! {
      let __web0_self = arg.borrow::<#self_ty>(0, "self")?;
      let __web0_self_arg = &*__web0_self;
    },
    Receiver::Exclusive => quote! {
      let mut __web0_self = arg.borrow_mut::<#self_ty>(0, "self")?;
      let __web0_self_arg = &mut *__web0_self;
    },
  };
  // The call takes the receiver, then the env of the call where the method
  // names one, then the arguments in the order of the signature.
  let self_arg = format_ident!("__web0_self_arg");
  let mut call_arg_li = vec![quote!(#self_arg)];
  if fn_spec.env.is_some() {
    call_arg_li.push(if fn_spec.env == Some(true) {
      quote!(*env)
    } else {
      quote!(env)
    });
  }
  for arg in &fn_spec.arg_li {
    let ident = &arg.ident;
    call_arg_li.push(quote!(#ident));
  }
  let call_expr = quote!(<#self_ty>::#name(#(#call_arg_li),*));
  let call = if fn_spec.returns_result {
    quote!(let value = #call_expr?;)
  } else {
    quote!(let value = #call_expr;)
  };
  let ret_tag = quote!(<#ret as ::web0_plugin::JsType>::TAG);
  quote! {
    #[doc(hidden)]
    static #name_static: &[u8] = #name_bytes;
    #[doc(hidden)]
    static #tag_static: [::web0_plugin::raw::Tag; #argc] =
      [::web0_plugin::raw::TAG_RES, #(#tag_li),*];
    #[doc(hidden)]
    static #arg_name_static: ::web0_plugin::NameLi<#argc> = unsafe {
      ::web0_plugin::NameLi::new([
        b"self\0".as_ptr().cast::<::core::ffi::c_char>(),
        #(#name_li),*
      ])
    };

    /// The entry of the method: the host fills the slots, the receiver first,
    /// and the wrapper borrows it, calls the method and writes the value back.
    ///
    /// # Safety
    ///
    /// The host passes the env and the slots of one call.
    #[doc(hidden)]
    pub unsafe extern "C" fn #entry(
      env: *mut ::web0_plugin::raw::Env,
      arg_li: *const ::web0_plugin::raw::Slot,
      argc: u32,
      ret: *mut ::web0_plugin::raw::Slot,
    ) -> ::web0_plugin::raw::Status {
      unsafe {
        ::web0_plugin::entry::run(env, arg_li, argc, ret, #js_name_lit, |env, arg| {
          #receiver
          #(#bind_li)*
          #call
          unsafe { ::web0_plugin::ToJs::to_slot(&value, env) }
        })
      }
    }

    /// The descriptor of the method: arg 0 is the receiver of the resource.
    #[doc(hidden)]
    pub static #desc: ::web0_plugin::raw::FnDesc = ::web0_plugin::raw::FnDesc {
      abi_version: ::web0_plugin::raw::ABI_VERSION,
      struct_size: ::core::mem::size_of::<::web0_plugin::raw::FnDesc>() as u32,
      name: #name_static.as_ptr().cast(),
      arg_tag_li: #tag_static.as_ptr(),
      argc: #tag_static.len() as u32,
      ret_tag: #ret_tag,
      entry: ::core::option::Option::Some(#entry),
      arg_name_li: #arg_name_static.as_ptr(),
      // A method takes no fast entry: the receiver of it is a wrapper of V8,
      // and unwrapping it goes through the host of the call.
      fast_entry: ::core::ptr::null_mut(),
    };
  }
}

/// The identifier of the type an impl is of.
fn type_ident(ty: &Type) -> Option<syn::Ident> {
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

/// Takes the `#[export]` of an item out of its attributes, where it has one.
fn take_export_attr(attr_li: &mut Vec<Attribute>) -> Option<Attribute> {
  let at = attr_li.iter().position(|attr| {
    attr
      .path()
      .segments
      .last()
      .is_some_and(|segment| segment.ident == "export")
  })?;
  Some(attr_li.remove(at))
}

/// Whether the type is a `Vec`, which the rest of the arguments crosses as.
fn is_vec(ty: &syn::Type) -> bool {
  let Type::Path(path) = ty else {
    return false;
  };
  path
    .path
    .segments
    .last()
    .is_some_and(|segment| segment.ident == "Vec")
}
