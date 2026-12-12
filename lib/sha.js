// SHA-256 of a text, hex.
const sha = (text) => new Bun.CryptoHasher('sha256').update(text).digest('hex')

export default sha
