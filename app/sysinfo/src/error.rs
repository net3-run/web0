use std::result::Result as StdResult;

use thiserror::Error;

pub type Result<T> = StdResult<T, Error>;

#[derive(Debug, Error)]
pub enum Error {
  #[error(transparent)]
  Sys(#[from] sysinfo::Error),
}
