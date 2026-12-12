//! What an exported function declares: its name, its parameters and the value
//! it answers with.

use proc_macro2::Span;
use syn::{
  Attribute, Error, Expr, FnArg, GenericArgument, Ident, ImplItemFn, ItemFn, Lit, Meta, Pat,
  PathArguments, ReceiverKind, ReturnType, Type, parse::ParseStream,
};

/// The arguments of `#[export(...)]`.
#[derive(Default)]
pub struct ExportAttr {
  /// The name the page imports, where it is not the Rust one.
  pub js_name: Option<String>,
  /// The signature must be one a fast entry can take (0307).
  pub fast: bool,
  /// The function is not exported at all.
  pub skip: bool,
}

/// Reads `#[export(...)]` of an item.
pub fn parse_export(attr: &Attribute) -> syn::Result<ExportAttr> {
  if matches!(attr.meta, Meta::Path(_)) {
    return Ok(ExportAttr::default());
  }
  attr.parse_args_with(parse_export_args)
}

/// Reads the arguments of the attribute: `js_name = "..."`, `fast`, `skip`.
pub fn parse_export_args(input: ParseStream) -> syn::Result<ExportAttr> {
  let mut out = ExportAttr::default();
  while !input.is_empty() {
    let ident: Ident = input.parse()?;
    if ident == "js_name" {
      input.parse::<syn::Token![=]>()?;
      out.js_name = Some(input.parse::<syn::LitStr>()?.value());
    } else if ident == "fast" {
      out.fast = true;
    } else if ident == "skip" {
      out.skip = true;
    } else {
      return Err(Error::new(
        ident.span(),
        "an argument of #[export] is js_name = \"...\", fast or skip",
      ));
    }
    if input.peek(syn::Token![,]) {
      input.parse::<syn::Token![,]>()?;
    }
  }
  Ok(out)
}

/// The name a page imports: an identifier of JS, not empty and with no zero,
/// because the descriptor holds it as a C string and the page names it in an
/// import.
pub fn check_js_name(name: &str, span: proc_macro2::Span) -> syn::Result<()> {
  let error = || {
    Error::new(
      span,
      "the name a page imports is an identifier of JS: a letter, `_` or `$`, then letters, digits, `_` or `$`",
    )
  };
  let mut bytes = name.bytes();
  let Some(first) = bytes.next() else {
    return Err(error());
  };
  let start = |byte: u8| byte.is_ascii_alphabetic() || byte == b'_' || byte == b'$';
  if !start(first) {
    return Err(error());
  }
  if !bytes.all(|byte| start(byte) || byte.is_ascii_digit()) {
    return Err(error());
  }
  Ok(())
}

/// The name of an identifier as a JS one: a raw identifier loses its `r#`.
pub fn js_ident(ident: &Ident) -> String {
  let text = ident.to_string();
  text.strip_prefix("r#").unwrap_or(&text).to_owned()
}

/// One parameter of an exported function.
pub struct ArgSpec {
  /// The name of the parameter in Rust.
  pub ident: Ident,
  /// The type the value converts to.
  pub ty: Type,
}

/// An exported function, parsed.
pub struct FnSpec {
  /// The name of the function in Rust.
  pub ident: Ident,
  /// The name the page imports.
  pub js_name: String,
  /// The parameters, in order.
  pub arg_li: Vec<ArgSpec>,
  /// How the function takes the env of the call, where it takes it: by value, or
  /// by reference. The env is the first parameter and none of the arguments.
  pub env: Option<bool>,
  /// The value type, with `Result` unwrapped.
  pub ret: Type,
  /// Whether the function answers `Result<_, _>`, whose `Err` becomes the
  /// exception of the call.
  pub returns_result: bool,
  /// Whether the function is an `async fn`, whose answer is a Promise (0306).
  pub is_async: bool,
  /// The `///` lines of the function, joined by spaces.
  pub docs: String,
}

impl FnSpec {
  /// Reads the signature of `item`. `attr` carries the name the page imports.
  pub fn parse(item: &ItemFn, attr: &ExportAttr) -> syn::Result<Self> {
    let inputs = item.sig.inputs.iter().cloned().collect::<Vec<_>>();
    Self::read(&item.sig, &inputs, attr, docs_of(&item.attrs))
  }

  /// Reads the parameters of one signature, with the receiver of a method left
  /// out: `inputs` are the arguments of the call, in order.
  fn read(
    sig: &syn::Signature,
    inputs: &[FnArg],
    attr: &ExportAttr,
    docs: String,
  ) -> syn::Result<Self> {
    if !sig.generics.params.is_empty() {
      return Err(Error::new_spanned(
        &sig.generics,
        "an exported function takes no type parameters",
      ));
    }
    if sig.variadic.is_some() {
      return Err(Error::new_spanned(
        &sig.variadic,
        "an exported function takes no variadic arguments",
      ));
    }
    let mut arg_li = Vec::new();
    let mut env = None;
    for (at, input) in inputs.iter().enumerate() {
      let FnArg::Typed(typed) = input else {
        return Err(Error::new_spanned(
          input,
          "an exported function takes no self",
        ));
      };
      let Pat::Ident(pat) = &*typed.pat else {
        return Err(Error::new_spanned(
          &typed.pat,
          "an exported function names its arguments",
        ));
      };
      if let Some(by_value) = env_param(&typed.ty) {
        if at != 0 {
          return Err(Error::new_spanned(
            &typed.ty,
            "the env of the call is the first parameter of the function",
          ));
        }
        env = Some(by_value);
        continue;
      }
      arg_li.push(ArgSpec {
        ident: pat.ident.clone(),
        ty: (*typed.ty).clone(),
      });
    }
    let (ret, returns_result) = match &sig.output {
      ReturnType::Default => (syn::parse_quote!(()), false),
      ReturnType::Type(_, ty) => {
        result_inner(ty).map_or_else(|| ((**ty).clone(), false), |inner| (inner, true))
      }
    };
    let js_name = attr.js_name.clone().unwrap_or_else(|| js_ident(&sig.ident));
    check_js_name(&js_name, sig.ident.span())?;
    for arg in &arg_li {
      check_scalar_conversion(&arg.ty)?;
    }
    check_scalar_conversion(&ret)?;
    Ok(Self {
      ident: sig.ident.clone(),
      js_name,
      arg_li,
      env,
      ret,
      returns_result,
      is_async: sig.asyncness.is_some(),
      docs,
    })
  }
}

/// How an exported method takes its receiver.
#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Receiver {
  /// `&self`: a shared borrow of the resource for the call.
  Shared,
  /// `&mut self`: the only borrow of the resource for the call.
  Exclusive,
}

/// An exported method: the signature of the call and the borrow of its
/// receiver.
pub struct MethodSpec {
  /// The call itself: the parameters after the receiver.
  pub fn_spec: FnSpec,
  /// The borrow the entry takes on the receiver.
  pub receiver: Receiver,
}

impl MethodSpec {
  /// Reads the signature of a method of an `impl` of a resource. The receiver
  /// is the first parameter, and the env of the call, where it takes one, comes
  /// after it.
  pub fn parse(item: &ImplItemFn, attr: &ExportAttr) -> syn::Result<Self> {
    let sig = &item.sig;
    let mut receiver = None;
    let mut inputs = Vec::new();
    for (at, input) in sig.inputs.iter().enumerate() {
      match input {
        FnArg::Receiver(self_arg) if at == 0 => {
          // `&self` and `&mut self` borrow the value of the resource; a
          // receiver by value, and one of another type, are no method of it.
          let ReceiverKind::Reference(_, _, mutability) = &self_arg.kind else {
            return Err(Error::new_spanned(
              self_arg,
              "a method of a resource borrows its receiver: &self or &mut self",
            ));
          };
          receiver = Some(if mutability.is_some() {
            Receiver::Exclusive
          } else {
            Receiver::Shared
          });
        }
        FnArg::Receiver(self_arg) => {
          return Err(Error::new_spanned(
            self_arg,
            "the receiver of a method is its first parameter",
          ));
        }
        other => inputs.push(other.clone()),
      }
    }
    let Some(receiver) = receiver else {
      return Err(Error::new_spanned(
        &sig.ident,
        "a method of a resource takes self as its first parameter",
      ));
    };
    let fn_spec = FnSpec::read(sig, &inputs, attr, docs_of(&item.attrs))?;
    Ok(Self { fn_spec, receiver })
  }
}

/// The identifier of the descriptor of a method, by the type and the method.
pub fn method_desc_ident(type_ident: &Ident, ident: &Ident) -> Ident {
  Ident::new(
    &format!(
      "__WEB0_METHOD_{}_{}",
      js_ident(type_ident).to_uppercase(),
      js_ident(ident).to_uppercase()
    ),
    Span::call_site(),
  )
}

/// The identifier of the entry of a method, by the type and the method.
pub fn method_entry_ident(type_ident: &Ident, ident: &Ident) -> Ident {
  Ident::new(
    &format!(
      "__web0_method_{}_{}",
      js_ident(type_ident).to_lowercase(),
      js_ident(ident)
    ),
    Span::call_site(),
  )
}

/// The `T` of a `Result<T, _>`, where the type is one.
fn result_inner(ty: &Type) -> Option<Type> {
  let Type::Path(path) = ty else {
    return None;
  };
  let last = path.path.segments.last()?;
  if last.ident != "Result" {
    return None;
  }
  let PathArguments::AngleBracketed(args) = &last.arguments else {
    return None;
  };
  let mut type_li = args.args.iter().filter_map(|arg| match arg {
    GenericArgument::Type(ty) => Some(ty.clone()),
    _ => None,
  });
  let value = type_li.next()?;
  type_li.next()?;
  Some(value)
}

/// The `///` lines of an item, joined by spaces.
pub(crate) fn docs_of(attr_li: &[Attribute]) -> String {
  let mut text = String::new();
  for attr in attr_li {
    if !attr.path().is_ident("doc") {
      continue;
    }
    let Meta::NameValue(pair) = &attr.meta else {
      continue;
    };
    let Expr::Lit(lit) = &pair.value else {
      continue;
    };
    let Lit::Str(line) = &lit.lit else {
      continue;
    };
    if !text.is_empty() {
      text.push(' ');
    }
    text.push_str(line.value().trim());
  }
  text
}

/// Whether the type of the last parameter takes the extra arguments of the
/// call: `Rest<Value>` or `Vec<Value>`.
pub fn is_rest(ty: &Type) -> bool {
  let Type::Path(path) = ty else {
    return false;
  };
  let Some(last) = path.path.segments.last() else {
    return false;
  };
  let outer = last.ident.to_string();
  if outer != "Rest" && outer != "Vec" {
    return false;
  }
  let PathArguments::AngleBracketed(args) = &last.arguments else {
    return false;
  };
  let Some(GenericArgument::Type(Type::Path(inner))) = args.args.first() else {
    return false;
  };
  inner
    .path
    .segments
    .last()
    .is_some_and(|segment| segment.ident == "Value")
}

/// Whether a parameter is the env of the call: `Env` by value, or `&Env`, and
/// then the first one.
fn env_param(ty: &Type) -> Option<bool> {
  let is_env = |ty: &Type| {
    let Type::Path(path) = ty else {
      return false;
    };
    path.qself.is_none()
      && path
        .path
        .segments
        .last()
        .is_some_and(|segment| segment.ident == "Env")
  };
  match ty {
    Type::Reference(reference) => is_env(&reference.elem).then_some(false),
    other => is_env(other).then_some(true),
  }
}

/// The `T` of a `&T` or `&mut T` parameter of a resource, with whether the
/// borrow is exclusive. `&str` and a slice cross as bytes, by their own
/// conversions, and are no resource; a reference to a scalar is neither, and says
/// so.
pub fn resource_ref(ty: &Type) -> Option<(&Type, bool)> {
  let Type::Reference(reference) = ty else {
    return None;
  };
  match &*reference.elem {
    Type::Path(path) if path.qself.is_none() && path.path.is_ident("str") => None,
    Type::Slice(_) => None,
    other => Some((other, reference.mutability.is_some())),
  }
}

/// Whether the type is a scalar, which no plugin borrows: the scalars cross as
/// values of their own, and a reference to one is a bug of the signature.
pub fn is_scalar(ty: &Type) -> bool {
  const SCALAR_LI: [&str; 12] = [
    "bool", "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "isize", "usize", "f64",
  ];
  let Type::Path(path) = ty else {
    return false;
  };
  path.qself.is_none()
    && path
      .path
      .segments
      .last()
      .is_some_and(|segment| SCALAR_LI.contains(&segment.ident.to_string().as_str()))
}

/// A scalar the conversions of the SDK do not take, with the type to use
/// instead. The bound of the conversion trait names the type alone; the
/// signature says what to write.
fn check_scalar_conversion(ty: &Type) -> syn::Result<()> {
  let Type::Path(path) = ty else {
    return Ok(());
  };
  if path.qself.is_some() || path.path.segments.len() != 1 {
    return Ok(());
  }
  let name = path
    .path
    .segments
    .last()
    .map(|segment| segment.ident.to_string());
  let hint = match name.as_deref() {
    Some("i128" | "u128") => "a 128 bit integer has no conversion of the host: use i64 or u64",
    Some("f32") => "an f32 has no conversion of the host: use f64",
    _ => return Ok(()),
  };
  Err(Error::new_spanned(ty, hint))
}

/// The identifier of the descriptor a `#[export]` function generates.
pub fn desc_ident(ident: &Ident) -> Ident {
  let upper = js_ident(ident).to_uppercase();
  Ident::new(&format!("__WEB0_FN_{upper}"), Span::call_site())
}

/// The type as a metadata line spells it: the spaces of the tokens of a path
/// out, but the one between `mut` and the type it borrows in.
pub fn type_text(ty: &Type) -> String {
  let text = quote::quote!(#ty).to_string();
  let mut out = String::with_capacity(text.len());
  let mut space = false;
  for c in text.chars() {
    if c == ' ' {
      space = true;
      continue;
    }
    let attach_left = matches!(
      c,
      '<' | '>' | '(' | ')' | '[' | ']' | ',' | ':' | '&' | '\''
    );
    let attach_right = out
      .chars()
      .last()
      .is_some_and(|prev| matches!(prev, '<' | '>' | '(' | '[' | '&' | '\'' | ':'));
    if space && !out.is_empty() && !attach_left && !attach_right {
      out.push(' ');
    }
    out.push(c);
    space = false;
  }
  out
}
