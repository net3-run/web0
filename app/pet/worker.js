// The module worker of the desktop pet (1306): a small sum runs off the
// render thread, and the page reads the result back.
const sumTo = (n) => {
  let sum = 0
  for (let i = 1; i <= n; ++i) {
    sum += i
  }
  return sum
}

self.onmessage = ({ data }) => {
  self.postMessage(sumTo(data.n))
}
