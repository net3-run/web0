//! The expansion of `#[derive(FromJs, ToJs)]` for a struct: every field is a
//! property of the JS object, by the name the field has or the one
//! `#[web0(js_name = "...")]` gives it.

use proc_macro2::{Span, TokenStream};
use quote::{format_ident, quote};
use syn::{Data, DeriveInput, Error, Fields, LitStr};

use crate::{
  meta,
  sig::{self, js_ident},
};

/// The name of one field on the JS side.
fn field_js_name(field: &syn::Field) -> syn::Result<String> {
  let mut name = None;
  for attr in &field.attrs {
    if !attr.path().is_ident("web0") {
      continue;
    }
    attr.parse_nested_meta(|meta| {
      if meta.path.is_ident("js_name") {
        name = Some(meta.value()?.parse::<LitStr>()?.value());
        Ok(())
      } else {
        Err(meta.error("an argument of #[web0] is js_name = \"...\""))
      }
    })?;
  }
  let Some(ident) = field.ident.as_ref() else {
    return Err(Error::new_spanned(
      field,
      "a struct of the plugin names its fields",
    ));
  };
  let name = name.unwrap_or_else(|| js_ident(ident));
  if name.is_empty() || name.contains('\0') {
    return Err(Error::new_spanned(
      field,
      "the name of a field is not empty and holds no zero",
    ));
  }
  Ok(name)
}

/// The fields of the struct, the names they cross as, and their docs.
fn fields_of(input: &DeriveInput) -> syn::Result<Vec<(syn::Ident, syn::Type, String, String)>> {
  if !input.generics.params.is_empty() {
    return Err(Error::new_spanned(
      &input.generics,
      "a struct of the plugin takes no type parameters",
    ));
  }
  let Data::Struct(data) = &input.data else {
    return Err(Error::new_spanned(
      &input.ident,
      "only a struct crosses the plugin boundary field by field",
    ));
  };
  let Fields::Named(fields) = &data.fields else {
    return Err(Error::new_spanned(
      &input.ident,
      "a struct of the plugin names its fields",
    ));
  };
  fields
    .named
    .iter()
    .map(|field| {
      let Some(ident) = field.ident.clone() else {
        return Err(Error::new_spanned(
          field,
          "a struct of the plugin names its fields",
        ));
      };
      Ok((
        ident,
        field.ty.clone(),
        field_js_name(field)?,
        sig::docs_of(&field.attrs),
      ))
    })
    .collect()
}

/// The metadata of the struct and its fields, for the `@typedef` of the
/// builder. Both derives write it; the builder drops the duplicate.
fn records_of(
  input: &DeriveInput,
  field_li: &[(syn::Ident, syn::Type, String, String)],
) -> syn::Result<()> {
  let ty = js_ident(&input.ident);
  meta::struct_record(&ty, &sig::docs_of(&input.attrs))?;
  for (ident, field_ty, js_name, docs) in field_li {
    meta::field_record(&ty, &js_ident(ident), js_name, field_ty, docs)?;
  }
  Ok(())
}

/// The key of a field in the process: interned once, on first use.
fn key_static(ident: &syn::Ident) -> syn::Ident {
  format_ident!("__WEB0_KEY_{}", ident.to_string().to_uppercase())
}

/// The `FromJs` of a struct, and its tag.
pub fn from_js(input: &DeriveInput) -> syn::Result<TokenStream> {
  let name = &input.ident;
  let type_name = LitStr::new(&name.to_string(), Span::call_site());
  let field_li = fields_of(input)?;
  records_of(input, &field_li)?;
  let init_li = field_li.iter().map(|(ident, _, js_name, _)| {
    let key = key_static(ident);
    let label = LitStr::new(&format!("the field \"{js_name}\""), Span::call_site());
    let text = LitStr::new(js_name, Span::call_site());
    quote! {
      #ident: {
        static #key: ::std::sync::OnceLock<u32> = ::std::sync::OnceLock::new();
        let key = env.key_cached(&#key, #text);
        env.get(value, key, #label)?
      }
    }
  });
  Ok(quote! {
    impl ::web0_plugin::JsType for #name {
      const TAG: ::web0_plugin::raw::Tag = ::web0_plugin::raw::TAG_VALUE;
      const NAME: &'static str = #type_name;
    }

    impl<'scope> ::web0_plugin::FromJs<'scope> for #name {
      unsafe fn from_slot(
        env: &::web0_plugin::Env<'scope>,
        slot: &::web0_plugin::raw::Slot,
      ) -> ::core::result::Result<Self, ::web0_plugin::JsError> {
        let value: ::web0_plugin::Value<'scope> =
          unsafe { ::web0_plugin::FromJs::from_slot(env, slot)? };
        ::core::result::Result::Ok(Self {
          #(#init_li),*
        })
      }
    }
  })
}

/// The `ToJs` of a struct.
pub fn to_js(input: &DeriveInput) -> syn::Result<TokenStream> {
  let name = &input.ident;
  let field_li = fields_of(input)?;
  records_of(input, &field_li)?;
  let set_li = field_li.iter().map(|(ident, _, js_name, _)| {
    let key = key_static(ident);
    let text = LitStr::new(js_name, Span::call_site());
    quote! {
      {
        static #key: ::std::sync::OnceLock<u32> = ::std::sync::OnceLock::new();
        let key = env.key_cached(&#key, #text);
        env.set(value, key, &self.#ident)?;
      }
    }
  });
  Ok(quote! {
    impl ::web0_plugin::ToJs for #name {
      unsafe fn to_slot(
        &self,
        env: &::web0_plugin::Env<'_>,
      ) -> ::core::result::Result<::web0_plugin::raw::Slot, ::web0_plugin::JsError> {
        let value = env.new_object();
        #(#set_li)*
        unsafe { ::web0_plugin::ToJs::to_slot(&value, env) }
      }
    }
  })
}
