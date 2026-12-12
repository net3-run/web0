//! The plan of a fast entry (0307): what a signature of an `#[export]`
//! function can answer to the fast call of V8, and the tokens of the entry.
//!
//! The fast call carries a 32 bit integer, a double, a one byte string or the
//! receiver of a method, and it answers void, a 32 bit integer or a double. A
//! scalar signature reaches no call of the host; a method reaches it for the
//! borrow of its receiver alone. A signature outside that set stays on the slow
//! path, and `#[export(fast)]` turns the reason into a compile error.
//!
//! The integer of the fast call crosses as the double of the call site, and the
//! entry checks the integrality and the range itself: V8 cuts a value past the
//! width of the type, where the slow path throws, and the two paths promise the
//! same answer. A boolean, and a 64 bit integer (which V8 cuts, and which a
//! BigInt past the safe range does not reach), stay with the slow path.

use proc_macro2::{Span, TokenStream};
use quote::quote;
use syn::{Ident, LitStr, Type};

use crate::sig::{self, FnSpec, Receiver};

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
      // The host takes a 32 bit integer as the double of the call site: the
      // entry checks the integrality and the range, and V8 never cuts the
      // value behind the back of the entry.
      Self::I32 | Self::U32 => quote!(f64),
      Self::I64 => quote!(i64),
      Self::U64 => quote!(u64),
      Self::F64 => quote!(f64),
      // V8 hands a string over as the pointer to its one byte form, on the
      // stack of the call.
      Self::Str => quote!(*const ::web0_plugin::raw::FastOneByteString),
    }
  }

  /// The scalar the entry answers with, from the form of the value.
  fn ret(self) -> Option<Ret> {
    Some(match self {
      Self::I32 => Ret::I32,
      Self::U32 => Ret::U32,
      Self::F64 => Ret::F64,
      // A string crosses as an argument alone, and a boolean and a 64 bit
      // integer stay on the slow path: the caller checked the argument side,
      // and the answer side refuses them before the plan is made.
      Self::Str | Self::Bool | Self::I64 | Self::U64 => return None,
    })
  }
}

/// What a fast entry answers with, as the fast call takes it back.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Ret {
  Void,
  I32,
  U32,
  F64,
}

impl Ret {
  /// The form of the value the answer is one of.
  fn form(self) -> Option<Form> {
    match self {
      Self::Void => None,
      Self::I32 => Some(Form::I32),
      Self::U32 => Some(Form::U32),
      Self::F64 => Some(Form::F64),
    }
  }

  /// The type of the C answer in the signature of the entry.
  fn c_type(self) -> TokenStream {
    match self {
      Self::Void => quote!(()),
      Self::I32 => quote!(i32),
      Self::U32 => quote!(u32),
      Self::F64 => quote!(f64),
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
  /// The call is of scalars of the exact width alone, and answers one: the
  /// entry reads neither the host, nor the env of the context, nor the arena.
  pub plain: bool,
}

impl FastPlan {
  /// Whether the entry keeps bytes of its arguments in the arena of the call.
  fn needs_arena(&self) -> bool {
    self.arg_li.iter().any(|arg| arg.form == Form::Str)
  }
}

/// The form of a scalar, from the type as the function spells it. A type
/// alias of a scalar reads as the alias: the assertion takes the type as
/// written. A path of more than one segment is no scalar of the SDK, however
/// its last segment is named.
fn scalar_form(ty: &Type) -> Option<Form> {
  let Type::Path(path) = ty else {
    return None;
  };
  if path.qself.is_some() || path.path.segments.len() != 1 {
    return None;
  }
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
  if path.qself.is_some() || path.path.segments.len() != 1 {
    return None;
  }
  let name = path.path.segments.last()?.ident.to_string();
  Some(match name.as_str() {
    "i32" => Form::I32,
    "u32" => Form::U32,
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
    return Err("an async function answers a Promise, which no fast call carries back");
  }
  if spec.env.is_some() {
    return Err("a fast call reaches no host, and an argument of Env is the table of the host");
  }
  let mut arg_li = Vec::with_capacity(spec.arg_li.len());
  for arg in &spec.arg_li {
    if sig::resource_ref(&arg.ty).is_some() {
      return Err(
        "a borrow of a resource goes through the host of the call, which the fast call of a function cannot reach",
      );
    }
    if sig::is_rest(&arg.ty) {
      return Err(
        "the rest of the arguments crosses as a value of the host, which a fast call cannot take",
      );
    }
    if is_option(&arg.ty) {
      return Err(
        "an optional argument crosses as the slot of the host, which a fast call cannot take",
      );
    }
    let form = if is_str(&arg.ty) {
      Form::Str
    } else {
      scalar_form(&arg.ty).ok_or(
        "the argument has no value of JS a fast call can take: only the scalars of the SDK and single byte strings cross on their own",
      )?
    };
    match form {
      Form::Bool => {
        return Err(
          "a boolean crosses a fast call as the truth of any value, where the slow path takes a boolean alone",
        );
      }
      Form::I64 | Form::U64 => {
        return Err(
          "a 64 bit integer stays on the slow path: V8 cuts the value to its width, where the slow path keeps the BigInt and its range",
        );
      }
      Form::I32 | Form::U32 | Form::F64 | Form::Str => {}
    }
    arg_li.push(FastArg {
      form,
      rust: arg.ty.clone(),
    });
  }
  let ret = if is_unit(&spec.ret) {
    Ret::Void
  } else {
    scalar_form(&spec.ret)
      .ok_or("the function answers a value of the host, which a fast call cannot answer: V8 takes a scalar or nothing back")?
      .ret()
      .ok_or(
        "the fast call answers void, i32, u32 or f64, and this value stays on the slow path",
      )?
  };
  // A plain signature answers a scalar of the exact width of its form with no
  // conversion that can fail: the entry reaches no host and no arena, and a
  // failed call has no value of its own to answer.
  let plain = !spec.returns_result
    && (ret == Ret::Void || exact_form(&spec.ret).is_some())
    && arg_li.iter().all(|arg| exact_form(&arg.rust).is_some());
  Ok(FastPlan {
    ret,
    ret_rust: spec.ret.clone(),
    arg_li,
    plain,
  })
}

/// The plan of a fast entry of a method of a resource, or the reason the
/// method stays on the slow path: the receiver and the arguments cross as
/// scalars alone.
pub fn fast_method_sig(spec: &FnSpec) -> Result<FastPlan, &'static str> {
  let plan = fast_sig(spec)?;
  if plan.needs_arena() {
    return Err(
      "a method of a resource takes no text on the fast call: the borrow of its receiver needs the host, and the bytes of a string are no part of it",
    );
  }
  Ok(plan)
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

/// The tokens of the fast entry of one function, or of one method of a
/// resource: V8 calls it where the call site is optimized, the slow entry
/// everywhere else. `receiver` is the type of a method and its borrow, and the
/// borrow of it is the one the host lends the entry.
pub fn tokens(
  spec: &FnSpec,
  plan: &FastPlan,
  receiver: Option<(&Type, Receiver)>,
  fast: &Ident,
) -> TokenStream {
  let name = &spec.ident;
  let js_name = LitStr::new(&spec.js_name, Span::call_site());
  let c_ret = plan.ret.c_type();
  let c_param_li = plan.arg_li.iter().zip(&spec.arg_li).map(|(arg, spec_arg)| {
    let c_type = arg.form.c_type();
    let arg_name = &spec_arg.ident;
    quote!(#arg_name: #c_type)
  });
  let conversion_li = plan.arg_li.iter().zip(&spec.arg_li).map(|(arg, spec_arg)| {
    let arg_name = &spec_arg.ident;
    let at = sig::js_ident(arg_name);
    if arg.form == Form::Str {
      // The bytes of V8 are read where they are: ASCII is UTF-8 as it stands,
      // and a byte of Latin-1 is transcoded into the arena of the call.
      let error = arg_error(&js_name, &at);
      quote! {
        let #arg_name: &str =
          unsafe { ::web0_plugin::entry::fast_text(#arg_name) } #error;
      }
    } else if arg.form == Form::F64 {
      // The type of the function is the one of the call: no conversion.
      quote!()
    } else {
      // The integer of the call crosses as a double: the entry checks its
      // integrality and its range, the same as the slow path checks them.
      let rust = &arg.rust;
      let error = arg_error(&js_name, &at);
      quote! {
        let #arg_name: #rust = ::web0_plugin::convert::fast_int(#arg_name) #error;
      }
    }
  });
  let arg_ident_li = spec.arg_li.iter().map(|arg| &arg.ident);
  let call_expr = match receiver {
    Some((ty, _)) => quote!(<#ty>::#name(__web0_self, #(#arg_ident_li),*)),
    None => quote!(#name(#(#arg_ident_li),*)),
  };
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
  let body = quote! {
    #(#conversion_li)*
    #call
    ::core::result::Result::Ok(#ret_value)
  };
  let run = match receiver {
    Some((ty, Receiver::Shared)) => quote! {
      ::web0_plugin::entry::fast_borrow::<#ty, _, _>(
        __web0_opts, __web0_recv, |__web0_self| { #body })
    },
    Some((ty, Receiver::Exclusive)) => quote! {
      ::web0_plugin::entry::fast_borrow_mut::<#ty, _, _>(
        __web0_opts, __web0_recv, |__web0_self| { #body })
    },
    // The plain signature reads no host and no arena: the scalars of the call
    // are the only thing it touches.
    None if plan.plain => quote! {
      ::web0_plugin::entry::fast_run(__web0_opts, || { #body })
    },
    None if plan.needs_arena() => quote! {
      ::web0_plugin::entry::fast_run_arena(__web0_opts, || { #body })
    },
    None => quote! {
      ::web0_plugin::entry::fast_run(__web0_opts, || { #body })
    },
  };
  quote! {
    /// The fast entry (0307): V8 calls it where the call site is optimized,
    /// and the slow entry everywhere else. The receiver of the call comes
    /// first, then one argument per tag of the descriptor, and the options of
    /// the fast call last, which name the isolate of the context.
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
      unsafe { #run }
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
  use super::{FastPlan, Form, Ret, fast_method_sig, fast_sig};
  use crate::sig::{ExportAttr, FnSpec, MethodSpec};

  fn plan_of(item: syn::ItemFn) -> Result<FastPlan, String> {
    let spec = FnSpec::parse(&item, &ExportAttr::default()).expect("the signature");
    fast_sig(&spec).map_err(str::to_owned)
  }

  #[test]
  fn scalars_and_a_string_cross_the_fast_call() {
    let plan = plan_of(syn::parse_quote! {
      fn f(a: u32, b: &str, c: f64) -> u32 { 0 }
    })
    .expect("the plan");
    assert_eq!(
      plan.arg_li.iter().map(|arg| arg.form).collect::<Vec<_>>(),
      [Form::U32, Form::Str, Form::F64]
    );
    assert_eq!(plan.ret, Ret::U32);
    // The narrow types ride in the form of the wider kind they are ranged in.
    let plan = plan_of(syn::parse_quote! {
      fn f(a: i8, b: u16, c: i32) -> i32 { 0 }
    })
    .expect("the plan");
    assert_eq!(
      plan.arg_li.iter().map(|arg| arg.form).collect::<Vec<_>>(),
      [Form::I32, Form::U32, Form::I32]
    );
    assert_eq!(plan.ret, Ret::I32);
  }

  #[test]
  fn a_result_of_a_scalar_is_the_fast_call_of_it() {
    let plan = plan_of(syn::parse_quote! {
      fn f(a: u32) -> Result<u32, String> { Ok(0) }
    })
    .expect("the plan");
    assert_eq!(plan.ret, Ret::U32);
    let plan = plan_of(syn::parse_quote! {
      fn f(a: u32) { }
    })
    .expect("the plan");
    assert_eq!(plan.ret, Ret::Void);
  }

  #[test]
  fn a_plain_signature_reads_no_host_and_no_arena() {
    let plan =
      plan_of(syn::parse_quote! { fn f(a: u32, b: i32) -> f64 { 0.0 } }).expect("the plan");
    assert!(plan.plain);
    assert!(!plan.needs_arena());
    // A zero argument signature carries the receiver and the options alone, and
    // still crosses the fast call.
    let plan = plan_of(syn::parse_quote! { fn f() -> u32 { 0 } }).expect("the plan");
    assert!(plan.plain);
    assert!(plan.arg_li.is_empty());
    // A string keeps its bytes in the arena, a narrow type is ranged in the
    // entry, and a Result answers through the error branch: none of them is
    // plain.
    assert!(
      !plan_of(syn::parse_quote! { fn f(a: &str) -> u32 { 0 } })
        .expect("the plan")
        .plain
    );
    assert!(
      !plan_of(syn::parse_quote! { fn f(a: i8) -> i8 { 0 } })
        .expect("the plan")
        .plain
    );
    assert!(
      !plan_of(syn::parse_quote! { fn f(a: u32) -> Result<u32, String> { Ok(0) } })
        .expect("the plan")
        .plain
    );
  }

  #[test]
  fn a_method_crosses_the_fast_call_with_the_scalars_of_its_arguments() {
    let method =
      |item: syn::ImplItemFn| MethodSpec::parse(&item, &ExportAttr::default()).expect("the method");
    let spec = method(syn::parse_quote! {
      fn get(&self) -> u32 { 0 }
    });
    let plan = fast_method_sig(&spec.fn_spec).expect("the plan");
    assert!(plan.plain);
    let spec = method(syn::parse_quote! {
      fn add(&mut self, by: u32) -> u32 { by }
    });
    assert!(fast_method_sig(&spec.fn_spec).is_ok());
    // A method takes no text and no borrow of a resource on the fast call: the
    // host lends the receiver alone.
    let spec = method(syn::parse_quote! {
      fn read(&self, text: &str) -> u32 { 0 }
    });
    assert!(fast_method_sig(&spec.fn_spec).is_err());
    let spec = method(syn::parse_quote! {
      fn read(&self, meter: &Meter) -> u32 { 0 }
    });
    assert!(fast_method_sig(&spec.fn_spec).is_err());
  }

  #[test]
  fn the_shapes_outside_the_fast_call_stay_on_the_slow_path() {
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
    assert!(plan_of(syn::parse_quote! { fn f(a: u32) -> &'static str { "" } }).is_err());
    assert!(plan_of(syn::parse_quote! { fn f(a: u32) -> Vec<u32> { Vec::new() } }).is_err());
    assert!(plan_of(syn::parse_quote! { fn f(a: u32) -> (u32, u32) { (0, 0) } }).is_err());
    // A boolean, and a 64 bit integer, cross another way than the slow entry
    // marshals them: the host keeps them on the slow path.
    assert!(plan_of(syn::parse_quote! { fn f(a: bool) -> u32 { 0 } }).is_err());
    assert!(plan_of(syn::parse_quote! { fn f(a: i64) -> i64 { 0 } }).is_err());
    assert!(plan_of(syn::parse_quote! { fn f(a: u64) -> u64 { 0 } }).is_err());
    assert!(plan_of(syn::parse_quote! { fn f(a: usize) -> u32 { 0 } }).is_err());
    assert!(plan_of(syn::parse_quote! { fn f(a: u32 ) -> bool { false } }).is_err());
    // A path of more than one segment is no scalar, however its last segment
    // is named.
    assert!(plan_of(syn::parse_quote! { fn f(a: other::u32) -> u32 { 0 } }).is_err());
  }
}
