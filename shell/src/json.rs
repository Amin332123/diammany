//! Minimal JSON parser + writer, std-only, written from scratch.
//! Same safety rules as the C++ side: size/depth limits, clean errors.

use std::fmt::Write as _;

#[derive(Clone, Debug, PartialEq)]
pub enum Json {
    Null,
    Bool(bool),
    Number(f64),
    String(String),
    Array(Vec<Json>),
    Object(Vec<(String, Json)>),
}

impl Json {
    pub fn obj() -> Json {
        Json::Object(Vec::new())
    }
    pub fn get(&self, key: &str) -> Option<&Json> {
        match self {
            Json::Object(pairs) => pairs.iter().find(|(k, _)| k == key).map(|(_, v)| v),
            _ => None,
        }
    }
    pub fn get_str(&self, key: &str) -> Option<&str> {
        match self.get(key) {
            Some(Json::String(s)) => Some(s),
            _ => None,
        }
    }
    pub fn get_num(&self, key: &str) -> Option<f64> {
        match self.get(key) {
            Some(Json::Number(n)) => Some(*n),
            _ => None,
        }
    }
    pub fn get_bool(&self, key: &str) -> Option<bool> {
        match self.get(key) {
            Some(Json::Bool(b)) => Some(*b),
            _ => None,
        }
    }
    pub fn set(&mut self, key: &str, value: Json) {
        if let Json::Object(pairs) = self {
            if let Some(slot) = pairs.iter_mut().find(|(k, _)| k == key) {
                slot.1 = value;
                return;
            }
            pairs.push((key.to_string(), value));
        }
    }
    pub fn dump(&self) -> String {
        let mut out = String::new();
        self.dump_into(&mut out, 0);
        out
    }
    // Depth-capped: parsed values are <=64 deep; programmatically built
    // values deeper than 128 dump as null instead of overflowing stack.
    fn dump_into(&self, out: &mut String, depth: usize) {
        if depth > 128 {
            out.push_str("null");
            return;
        }
        match self {
            Json::Null => out.push_str("null"),
            Json::Bool(b) => out.push_str(if *b { "true" } else { "false" }),
            Json::Number(n) => {
                if !n.is_finite() {
                    out.push_str("null");
                } else if *n == n.floor() && n.abs() < 1e15 {
                    let _ = write!(out, "{:.0}", n);
                } else {
                    let _ = write!(out, "{}", n);
                }
            }
            Json::String(s) => {
                out.push('"');
                out.push_str(&escape(s));
                out.push('"');
            }
            Json::Array(items) => {
                out.push('[');
                for (i, item) in items.iter().enumerate() {
                    if i > 0 {
                        out.push(',');
                    }
                    item.dump_into(out, depth + 1);
                }
                out.push(']');
            }
            Json::Object(pairs) => {
                out.push('{');
                for (i, (k, v)) in pairs.iter().enumerate() {
                    if i > 0 {
                        out.push(',');
                    }
                    out.push('"');
                    out.push_str(&escape(k));
                    out.push_str("\":");
                    v.dump_into(out, depth + 1);
                }
                out.push('}');
            }
        }
    }
}

pub fn escape(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 8);
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\u{08}' => out.push_str("\\b"),
            '\u{0c}' => out.push_str("\\f"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => {
                let _ = write!(out, "\\u{:04x}", c as u32);
            }
            c => out.push(c),
        }
    }
    out
}

pub fn parse(text: &str) -> Result<Json, String> {
    parse_limited(text, 1 << 20, 64)
}

pub fn parse_limited(text: &str, max_bytes: usize, max_depth: usize) -> Result<Json, String> {
    let text = text.strip_prefix('\u{feff}').unwrap_or(text); // tolerate BOM
    if text.len() > max_bytes {
        return Err(format!(
            "JSON too large ({} bytes, limit {})",
            text.len(),
            max_bytes
        ));
    }
    let bytes = text.as_bytes();
    let mut p = Parser {
        b: bytes,
        i: 0,
        max_depth,
    };
    let value = p.value(0)?;
    p.ws();
    if p.i != bytes.len() {
        return Err(format!("trailing characters after JSON at byte {}", p.i));
    }
    Ok(value)
}

struct Parser<'a> {
    b: &'a [u8],
    i: usize,
    max_depth: usize,
}

impl<'a> Parser<'a> {
    fn err(&self, msg: &str) -> String {
        format!("{} at byte {}", msg, self.i)
    }
    fn ws(&mut self) {
        while self.i < self.b.len() && matches!(self.b[self.i], b' ' | b'\t' | b'\n' | b'\r') {
            self.i += 1;
        }
    }
    fn peek(&self) -> Option<u8> {
        self.b.get(self.i).copied()
    }

    fn value(&mut self, depth: usize) -> Result<Json, String> {
        if depth > self.max_depth {
            return Err(self.err("JSON nested too deep"));
        }
        self.ws();
        match self.peek() {
            None => Err(self.err("unexpected end of JSON")),
            Some(b'{') => self.object(depth),
            Some(b'[') => self.array(depth),
            Some(b'"') => Ok(Json::String(self.string()?)),
            Some(b't') => self.literal("true", Json::Bool(true)),
            Some(b'f') => self.literal("false", Json::Bool(false)),
            Some(b'n') => self.literal("null", Json::Null),
            Some(_) => self.number(),
        }
    }
    fn literal(&mut self, word: &str, value: Json) -> Result<Json, String> {
        if self.b.len() - self.i >= word.len()
            && &self.b[self.i..self.i + word.len()] == word.as_bytes()
        {
            self.i += word.len();
            Ok(value)
        } else {
            Err(self.err("bad literal"))
        }
    }
    fn object(&mut self, depth: usize) -> Result<Json, String> {
        self.i += 1; // {
                     // Index map keeps duplicate-key handling O(1) per key (a linear
                     // scan made 20k-key objects quadratic — CPU DoS on weak PCs).
                     // Duplicate keys: last wins, first position kept (set() semantics).
        let mut pairs: Vec<(String, Json)> = Vec::new();
        let mut index: std::collections::HashMap<String, usize> = std::collections::HashMap::new();
        self.ws();
        if self.peek() == Some(b'}') {
            self.i += 1;
            return Ok(Json::Object(pairs));
        }
        loop {
            if pairs.len() > 8192 {
                return Err(self.err("too many object keys"));
            }
            self.ws();
            if self.peek() != Some(b'"') {
                return Err(self.err("expected object key string"));
            }
            let key = self.string()?;
            self.ws();
            if self.peek() != Some(b':') {
                return Err(self.err("expected ':' in object"));
            }
            self.i += 1;
            let value = self.value(depth + 1)?;
            match index.get(&key) {
                Some(&slot) => pairs[slot].1 = value,
                None => {
                    index.insert(key.clone(), pairs.len());
                    pairs.push((key, value));
                }
            }
            self.ws();
            match self.peek() {
                Some(b',') => {
                    self.i += 1;
                }
                Some(b'}') => {
                    self.i += 1;
                    return Ok(Json::Object(pairs));
                }
                _ => return Err(self.err("expected ',' or '}' in object")),
            }
        }
    }
    fn array(&mut self, depth: usize) -> Result<Json, String> {
        self.i += 1; // [
        let mut items = Vec::new();
        self.ws();
        if self.peek() == Some(b']') {
            self.i += 1;
            return Ok(Json::Array(items));
        }
        loop {
            if items.len() > 100_000 {
                return Err(self.err("array too large"));
            }
            items.push(self.value(depth + 1)?);
            self.ws();
            match self.peek() {
                Some(b',') => {
                    self.i += 1;
                }
                Some(b']') => {
                    self.i += 1;
                    return Ok(Json::Array(items));
                }
                _ => return Err(self.err("expected ',' or ']' in array")),
            }
        }
    }
    fn hex4(&mut self) -> Result<u32, String> {
        if self.b.len() - self.i < 4 {
            return Err(self.err("bad \\u escape"));
        }
        let mut cp: u32 = 0;
        for _ in 0..4 {
            let c = self.b[self.i] as char;
            self.i += 1;
            cp = (cp << 4) | c.to_digit(16).ok_or_else(|| self.err("bad \\u escape"))?;
        }
        Ok(cp)
    }
    fn string(&mut self) -> Result<String, String> {
        self.i += 1; // opening quote
        let mut out = String::new();
        loop {
            let c = self.peek().ok_or_else(|| self.err("unterminated string"))?;
            self.i += 1;
            match c {
                b'"' => return Ok(out),
                0x00..=0x1f => return Err(self.err("control character in string")),
                b'\\' => {
                    let e = self.peek().ok_or_else(|| self.err("unterminated escape"))?;
                    self.i += 1;
                    match e {
                        b'"' => out.push('"'),
                        b'\\' => out.push('\\'),
                        b'/' => out.push('/'),
                        b'b' => out.push('\u{08}'),
                        b'f' => out.push('\u{0c}'),
                        b'n' => out.push('\n'),
                        b'r' => out.push('\r'),
                        b't' => out.push('\t'),
                        b'u' => {
                            let mut cp = self.hex4()?;
                            if (0xD800..=0xDBFF).contains(&cp) {
                                if self.peek() == Some(b'\\')
                                    && self.b.get(self.i + 1) == Some(&b'u')
                                {
                                    self.i += 2;
                                    let lo = self.hex4()?;
                                    if !(0xDC00..=0xDFFF).contains(&lo) {
                                        return Err(self.err("bad surrogate pair"));
                                    }
                                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                } else {
                                    return Err(self.err("lone high surrogate"));
                                }
                            } else if (0xDC00..=0xDFFF).contains(&cp) {
                                return Err(self.err("lone low surrogate"));
                            }
                            out.push(
                                char::from_u32(cp)
                                    .ok_or_else(|| self.err("bad unicode codepoint"))?,
                            );
                        }
                        _ => return Err(self.err("bad escape")),
                    }
                }
                _ => {
                    // Copy the full UTF-8 sequence (input is a &str, so valid).
                    let start = self.i - 1;
                    let len = if c < 0x80 {
                        1
                    } else if c >> 5 == 0b110 {
                        2
                    } else if c >> 4 == 0b1110 {
                        3
                    } else {
                        4
                    };
                    let end = (start + len).min(self.b.len());
                    out.push_str(
                        std::str::from_utf8(&self.b[start..end])
                            .map_err(|_| self.err("bad utf-8"))?,
                    );
                    self.i = end;
                }
            }
        }
    }
    fn number(&mut self) -> Result<Json, String> {
        let start = self.i;
        if self.peek() == Some(b'-') {
            self.i += 1;
        }
        match self.peek() {
            Some(b'0') => {
                self.i += 1;
            }
            Some(b'1'..=b'9') => {
                while matches!(self.peek(), Some(b'0'..=b'9')) {
                    self.i += 1;
                }
            }
            _ => return Err(self.err("bad number")),
        }
        if self.peek() == Some(b'.') {
            self.i += 1;
            if !matches!(self.peek(), Some(b'0'..=b'9')) {
                return Err(self.err("bad number fraction"));
            }
            while matches!(self.peek(), Some(b'0'..=b'9')) {
                self.i += 1;
            }
        }
        if matches!(self.peek(), Some(b'e' | b'E')) {
            self.i += 1;
            if matches!(self.peek(), Some(b'+' | b'-')) {
                self.i += 1;
            }
            if !matches!(self.peek(), Some(b'0'..=b'9')) {
                return Err(self.err("bad number exponent"));
            }
            while matches!(self.peek(), Some(b'0'..=b'9')) {
                self.i += 1;
            }
        }
        let text = std::str::from_utf8(&self.b[start..self.i]).unwrap_or("");
        let value: f64 = text.parse().map_err(|_| self.err("bad number"))?;
        if !value.is_finite() {
            return Err(self.err("number out of range"));
        }
        Ok(Json::Number(value))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn round_trip() {
        let src = r#"{"model":"x","messages":[{"role":"user","content":"hi \"there\"\nline2"}],"max_tokens":64,"temperature":0.7,"stream":true,"nothing":null}"#;
        let j = parse(src).unwrap();
        assert_eq!(j.get_str("model"), Some("x"));
        assert_eq!(j.get_num("max_tokens"), Some(64.0));
        assert_eq!(j.get_bool("stream"), Some(true));
        let again = parse(&j.dump()).unwrap();
        assert_eq!(again.dump(), j.dump());
    }

    #[test]
    fn unicode_escapes() {
        let j = parse(r#""caf\u00e9 \ud83d\ude00""#).unwrap();
        assert_eq!(j, Json::String("café 😀".to_string()));
        assert_eq!(parse(&j.dump()).unwrap(), j);
    }

    #[test]
    fn numbers() {
        let j = parse("[0,-1,3.25,1e3,-2.5E-2]").unwrap();
        if let Json::Array(items) = j {
            assert_eq!(items[2], Json::Number(3.25));
            assert_eq!(items[3], Json::Number(1000.0));
        } else {
            panic!("not array");
        }
        assert_eq!(Json::Number(64.0).dump(), "64");
    }

    #[test]
    fn malformed_fails_cleanly() {
        for bad in [
            "",
            "{",
            "[1,]",
            "{\"a\":}",
            "{\"a\":1}x",
            "\"unterminated",
            "[01]",
            "tru",
            "{\"a\" 1}",
            "\"bad\\q\"",
            "\"\\ud800\"",
            "\"\\udc00\"",
            "[1e999]",
            "{'a':1}",
            "[1 2]",
            "nul",
        ] {
            assert!(parse(bad).is_err(), "should fail: {bad}");
        }
        assert!(parse(&"[".repeat(200)).is_err());
        assert!(parse_limited(&" ".repeat(100), 10, 64).is_err());
    }

    #[test]
    fn duplicate_keys_last_wins_and_bom() {
        let j = parse("\u{feff}{\"a\":1,\"b\":2,\"a\":3}").unwrap();
        assert_eq!(j.get_num("a"), Some(3.0));
        assert_eq!(j.dump(), "{\"a\":3,\"b\":2}");
    }
    #[test]
    fn build_and_escape() {
        let mut o = Json::obj();
        o.set("a", Json::String("x\"y\\z\u{1}".to_string()));
        o.set("n", Json::Number(3.0));
        let back = parse(&o.dump()).unwrap();
        assert_eq!(back.get_str("a"), Some("x\"y\\z\u{1}"));
    }
}
