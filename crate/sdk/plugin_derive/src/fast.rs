//! The plan of a fast entry (0307): what a signature of an `#[export]`
//! function can answer to the fast call of V8, and the tokens of the entry.
//!
//! The fast call carries scalars, a single byte string, a boolean or nothing
//! back, and it reaches no call of the host: the receiver of the call and the
//! options of it (which name the isolate) are all it gets beside its
//! arguments. A signature outside that set stays on the slow path, and
//! `#[export(fast)]` turns the reason into a compile error.

use proc_macro2::{Span, TokenStream};
use quote::{format_ident, quote};
use syn::{Ident, LitStr, Type};

use crate::sig::{self, FnSpec};

/// How one argument crosses the fast call, as V8 hands it over.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Form {
  Bool,
  I32,
  U32,
  I64,
  U64,
  F64,
  Str,
}

impl Form {
  /// The type of the C form in the signature of the entry.
  pub fn c_type(self) -> TokenStream {
    match self {
      Self::Bool => quote!(bool),
      Self::I32 => quote!(i32),
      Self::U32 => quote!(u32),
      Self::I64 => quote!(i64),
      Self::U64 => quote!(u64),
      Self::F64 => quote!(f64),
      // V8 hands a string over as the pointer to its one byte form, on the
      // stack of the call.
      Self::Str => quote!(*const ::web0_plugin::raw::FastOneByteString),
    }
  }

  /// The scalar the entry answers with, from the form of the value.
  fn ret(self) -> Ret {
    match self {
      Self::Bool => Ret::Bool,
      Self::I32 => Ret::I32,
      Self::U32 => Ret::U32,
      Self::I64 => Ret::I64,
      Self::U64 => Ret::U64,
      Self::F64 => Ret::F64,
      // A string crosses as an argument alone; the caller checked that.
      Self::Str => Ret::Void,
    }
  }
}

/// What a fast entry answers with, as the fast call takes it back.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Ret {
  Void,
  Bool,
  I32,
  U32,
  I64,
  U64,
  F64,
}

impl Ret {
  /// The form of the value the answer is one of.
  fn form(self) -> Option<Form> {
    match self {
      Self::Void => None,
      Self::Bool => Some(Form::Bool),
      Self::I32 => Some(Form::I32),
      Self::U32 => Some(Form::U32),
      Self::I64 => Some(Form::I64),
      Self::U64 => Some(Form::U64),
      Self::F64 => Some(Form::F64),
    }
  }

  /// The type of the C answer in the signature of the entry.
  fn c_type(self) -> TokenStream {
    match self {
      Self::Void => quote!(()),
      Self::Bool => quote!(bool),
      Self::I32 => quote!(i32),
      Self::U32 => quote!(u32),
      Self::I64 => quote!(i64),
      Self::U64 => quote!(u64),
      Self::F64 => quote!(f64),
    }
  }

  /// The default the entry answers where the call throws: all zero, so the
  /// page reads the exception and a value that names nothing of its kind.
  fn zero(self) -> TokenStream {
    match self {
      Self::Void => quote!(()),
      Self::Bool => quote!(false),
      Self::I32 => quote!(0i32),
      Self::U32 => quote!(0u32),
      Self::I64 => quote!(0i64),
      Self::U64 => quote!(0u64),
      Self::F64 => quote!(0.0f64),
    }
  }
}

/// One argument of the fast entry: the form V8 hands it over in, and the type
/// the function takes. A type narrower than its form is ranged in the entry.
pub struct FastArg {
  pub form: Form,
  pub rust: Type,
}

/// The plan of a fast entry of one function.
pub struct FastPlan {
  /// What the entry answers with.
  pub ret: Ret,
  /// The value the function answers with, widened where it is narrow.
  pub ret_rust: Type,
  /// The arguments, in the order of the signature.
  pub arg_li: Vec<FastArg>,
}

/// The form of a scalar, from the type as the function spells it. A type
/// alias of a scalar reads as the alias: the assertion takes the type as
/// written.
fn scalar_form(ty: &Type) -> Option<Form> {
  let Type::Path(path) = ty else {
    return None;
  };
  let name = path.path.segments.last()?.ident.to_string();
  Some(match name.as_str() {
    "bool" => Form::Bool,
    "i8" | "i16" | "i32" => Form::I32,
    "u8" | "u16" | "u32" => Form::U32,
    "i64" | "isize" => Form::I64,
    "u64" | "usize" => Form::U64,
    "f64" => Form::F64,
    _ => return None,
  })
}

/// The form the type fills alone, with no conversion: a narrower type than
/// its form is ranged in the entry, and widened on the way back.
fn exact_form(ty: &Type) -> Option<Form> {
  let Type::Path(path) = ty else {
    return None;
  };
  let name = path.path.segments.last()?.ident.to_string();
  Some(match name.as_str() {
    "bool" => Form::Bool,
    "i32" => Form::I32,
    "u32" => Form::U32,
    "i64" => Form::I64,
    "u64" => Form::U64,
    "f64" => Form::F64,
    _ => return None,
  })
}

/// Whether the type is `&str`, which crosses as the bytes of the call.
fn is_str(ty: &Type) -> bool {
  matches!(ty, Type::Reference(r) if r.mutability.is_none() && str_of(&r.elem))
}

fn str_of(ty: &Type) -> bool {
  matches!(ty, Type::Path(p) if p.qself.is_none() && p.path.is_ident("str"))
}

/// Whether the type is an `Option`, which crosses as the slot of the host.
fn is_option(ty: &Type) -> bool {
  let Type::Path(path) = ty else {
    return false;
  };
  path.qself.is_none()
    && path
      .path
      .segments
      .last()
      .is_some_and(|segment| segment.ident == "Option")
}

/// Whether the type answers with nothing.
fn is_unit(ty: &Type) -> bool {
  matches!(ty, Type::Tuple(tuple) if tuple.elems.is_empty())
}

/// The plan of a fast entry of `spec`, or the reason the signature stays on
/// the slow path.
pub fn fast_sig(spec: &FnSpec) -> Result<FastPlan, &'static str> {
  if spec.is_async {
    return Err("an async function answers a Promise, which no fast entry carries back");
  }
  if spec.env.is_some() {
    return Err("a fast entry calls no host, and an argument of Env is the table of the host");
  }
  // A fast entry carries the receiver and the options of the call beside its
  // arguments: a function without arguments has no use for it, and the SDK
  // leaves it on the slow path.
  if spec.args.is_empty() {
    return Err(
      "a function without arguments takes no fast entry: the receiver and the options of the call would be all it gets",
    );
  }
  let mut arg_li = Vec::with_capacity(spec.args.len());
  for arg in &spec.args {
    if sig::resource_ref(&arg.ty).is_some() {
      return Err(
        "a borrow of a resource goes through the host of the call, which a fast entry cannot reach (a later card moves it over)",
      );
    }
    if sig::is_rest(&arg.ty) {
      return Err(
        "the rest of the arguments crosses as a value of the host, which a fast entry cannot take",
      );
    }
    if is_option(&arg.ty) {
      return Err(
        "an optional argument crosses as the slot of the host, which a fast entry cannot take",
      );
    }
    let form = if is_str(&arg.ty) {
      Form::Str
    } else {
      scalar_form(&arg.ty).ok_or(
        "the argument has no value of JS a fast entry can take: only the scalars of the SDK and single byte strings cross on their own",
      )?
    };
    arg_li.push(FastArg {
      form,
      rust: arg.ty.clone(),
    });
  }
  let ret = if is_unit(&spec.ret) {
    Ret::Void
  } else {
    scalar_form(&spec.ret)
      .map(Form::ret)
      .ok_or("the function answers a value of the host, which a fast entry cannot answer: V8 takes a scalar, a boolean or nothing back")?
  };
  Ok(FastPlan {
    ret,
    ret_rust: spec.ret.clone(),
    arg_li,
  })
}

/// The error of one argument of the call, with the place in front of the
/// message, as the slow path writes it.
fn arg_error(js_name: &LitStr, at: &str) -> TokenStream {
  let at = LitStr::new(at, Span::call_site());
  quote! {
    .map_err(|__web0_error| {
      ::web0_plugin::entry::arg_error(__web0_error, #js_name, #at)
    })?
  }
}

/// The tokens of the fast entry of one function: V8 calls it where the call
/// site is optimized, the slow entry everywhere else.
pub fn tokens(spec: &FnSpec, plan: &FastPlan) -> TokenStream {
  let fast = format_ident!("__web0_fast_{}", sig::js_ident(&spec.ident));
  let name = &spec.ident;
  let js_name = LitStr::new(&spec.js_name, Span::call_site());
  let c_ret = plan.ret.c_type();
  let zero = plan.ret.zero();
  let c_param_li = plan.arg_li.iter().zip(&spec.args).map(|(arg, spec_arg)| {
    let c_type = arg.form.c_type();
    let arg_name = &spec_arg.ident;
    quote!(#arg_name: #c_type)
  });
  let conversion_li = plan.arg_li.iter().zip(&spec.args).map(|(arg, spec_arg)| {
    let arg_name = &spec_arg.ident;
    let at = sig::js_ident(arg_name);
    if arg.form == Form::Str {
      // The bytes of V8 are read where they are, and the text is ranged as
      // UTF-8, the same as the slow path ranges it.
      let error = arg_error(&js_name, &at);
      quote! {
        let #arg_name: &str =
          unsafe { ::web0_plugin::entry::fast_text(#arg_name) } #error;
      }
    } else if exact_form(&arg.rust) == Some(arg.form) {
      // The type of the function is the one of the call: no conversion.
      quote!()
    } else {
      // A narrower type than its form: the range of it is checked here, the
      // same as the slow path checks it.
      let rust = &arg.rust;
      let error = arg_error(&js_name, &at);
      quote! {
        let #arg_name: #rust = ::web0_plugin::convert::narrow(#arg_name) #error;
      }
    }
  });
  let arg_ident_li = spec.args.iter().map(|arg| &arg.ident);
  let call_expr = quote!(#name(#(#arg_ident_li),*));
  let call = if spec.returns_result {
    quote!(let value = #call_expr?;)
  } else {
    quote!(let value = #call_expr;)
  };
  // A type narrower than its answer is widened back, which loses nothing.
  let ret_value = if exact_form(&plan.ret_rust) == plan.ret.form() {
    quote!(value)
  } else {
    quote!(value as #c_ret)
  };
  quote! {
    /// The fast entry of the function (0307): V8 calls it where the call site
    /// is optimized, and the slow entry everywhere else. The receiver of the
    /// call comes first, then one argument per tag of the descriptor, and the
    /// options of the fast call last, which name the isolate of the context.
    ///
    /// # Safety
    ///
    /// V8 passes the arguments of one call; the entry borrows the bytes of a
    /// string, which live for the call.
    #[doc(hidden)]
    pub unsafe extern "C" fn #fast(
      __web0_recv: *const ::core::ffi::c_void,
      #(#c_param_li,)*
      __web0_opts: *mut ::web0_plugin::raw::FastApiCallbackOptions,
    ) -> #c_ret {
      unsafe {
        ::web0_plugin::entry::fast_run(__web0_opts, #zero, |_env| {
          #(#conversion_li)*
          #call
          ::core::result::Result::Ok(#ret_value)
        })
      }
    }
  }
}

/// The value of the tail field of the descriptor: the address of the fast
/// entry, as the pointer the ABI names, or null where there is none.
pub fn entry_ptr(plan: Option<(&FastPlan, &Ident)>) -> TokenStream {
  let Some((plan, fast)) = plan else {
    return quote!(::core::ptr::null_mut());
  };
  let c_type_li = plan.arg_li.iter().map(|arg| arg.form.c_type());
  let c_ret = plan.ret.c_type();
  quote!({
    // The address of the fast entry, as the ABI names it: the truth of its
    // signature is in the tags of the descriptor.
    let entry: unsafe extern "C" fn(
      *const ::core::ffi::c_void,
      #(#c_type_li,)*
      *mut ::web0_plugin::raw::FastApiCallbackOptions,
    ) -> #c_ret = #fast;
    entry as *mut ::core::ffi::c_void
  })
}

#[cfg(test)]
mod test {
  use super::{FastPlan, Form, Ret, fast_sig};
  use crate::sig::{ExportAttr, FnSpec};

  fn plan_of(item: syn::ItemFn) -> Result<FastPlan, String> {
    let spec = FnSpec::parse(&item, &ExportAttr::default()).expect("the signature");
    fast_sig(&spec).map_err(str::to_owned)
  }

  #[test]
  fn scalars_and_a_string_cross_the_fast_call() {
    let plan = plan_of(syn::parse_quote! {
      fn f(a: u32, b: &str, c: bool, d: f64, e: i64) -> u64 { 0 }
    })
    .expect("the plan");
    assert_eq!(
      plan.arg_li.iter().map(|arg| arg.form).collect::<Vec<_>>(),
      [Form::U32, Form::Str, Form::Bool, Form::F64, Form::I64]
    );
    assert_eq!(plan.ret, Ret::U64);
    // The narrow types ride in the form of the wider kind they are ranged in.
    let plan = plan_of(syn::parse_quote! {
      fn f(a: i8, b: u16, c: usize) -> i32 { 0 }
    })
    .expect("the plan");
    assert_eq!(
      plan.arg_li.iter().map(|arg| arg.form).collect::<Vec<_>>(),
      [Form::I32, Form::U32, Form::U64]
    );
    assert_eq!(plan.ret, Ret::I32);
  }

  #[test]
  fn a_result_of_a_scalar_is_the_fast_call_of_it() {
    let plan = plan_of(syn::parse_quote! {
      fn f(a: u32) -> Result<u64, String> { Ok(0) }
    })
    .expect("the plan");
    assert_eq!(plan.ret, Ret::U64);
    let plan = plan_of(syn::parse_quote! {
      fn f(a: u32) { }
    })
    .expect("the plan");
    assert_eq!(plan.ret, Ret::Void);
  }

  #[test]
  fn the_shapes_outside_the_fast_call_stay_on_the_slow_path() {
    // A function without arguments has the receiver and the options alone.
    assert!(plan_of(syn::parse_quote! { fn f() -> u32 { 0 } }).is_err());
    // An async function answers a Promise.
    assert!(plan_of(syn::parse_quote! { async fn f(a: u32) -> u32 { 0 } }).is_err());
    // The env of the call is the table of the host.
    assert!(plan_of(syn::parse_quote! { fn f(env: &Env<'_>, a: u32) -> u32 { 0 } }).is_err());
    // A borrow of a resource, an optional argument and the rest of them go
    // through the host.
    assert!(plan_of(syn::parse_quote! { fn f(a: &Meter) -> u32 { 0 } }).is_err());
    assert!(plan_of(syn::parse_quote! { fn f(a: Option<u32>) -> u32 { 0 } }).is_err());
    assert!(plan_of(syn::parse_quote! { fn f(a: u32, rest: Rest<Value>) -> u32 { 0 } }).is_err());
    // A value of JS crosses as a value, and a string answers as an owned one.
    assert!(plan_of(syn::parse_quote! { fn f(a: String) -> u32 { 0 } }).is_err());
    assert!(plan_of(syn::parse_quote! { fn f(a: Value) -> u32 { 0 } }).is_err());
    assert!(plan_of(syn::parse_quote! { fn f(a: u32) -> String { String::new() } }).is_err());
    assert!(plan_of(syn::parse_quote! { fn f(a: u32) -> Vec<u32> { Vec::new() } }).is_err());
    assert!(plan_of(syn::parse_quote! { fn f(a: u32) -> (u32, u32) { (0, 0) } }).is_err());
  }
}
