Object.defineProperty(Object.prototype, 'iterate', {
  value: function(callback) {
    for (let i = 0; i < this.length; i++) {
      callback(this[i], i)
    }
  },
  writable: true,
  configurable: true,
  enumerable: false
})
