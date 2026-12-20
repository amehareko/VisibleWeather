# -*- coding: utf-8 -*-
"""Convert data/xiaomi_weather.db (citys + provinces) into data/cities.tsv for VisibleWeather.

citys.province_id is zero-based (provinces._id - 1), verified against the bundled database.
Output columns (UTF-8, tab separated): city_num, province, city name (e.g. '北京.朝阳').
"""
import os
import sqlite3
import sys

def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    data_dir = os.path.join(root, 'data')
    db = os.path.join(data_dir, 'xiaomi_weather.db')
    out = os.path.join(data_dir, 'cities.tsv')
    con = sqlite3.connect(db)
    rows = con.execute(
        'select c.city_num, p.name, c.name from citys c '
        'left join provinces p on p._id = c.province_id + 1 order by c._id'
    ).fetchall()
    with open(out, 'w', encoding='utf-8', newline='\n') as f:
        for num, prov, name in rows:
            f.write('%s\t%s\t%s\n' % (num, prov or '', name))
    print('wrote %d cities -> %s' % (len(rows), out))

if __name__ == '__main__':
    sys.exit(main())