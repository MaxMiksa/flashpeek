import { mount } from "nsh";
import { SqlitePreview } from "../ui/SqlitePreview";
import type { SqliteTable } from "../sqlite-preview";

const first:SqliteTable = {columns:[{name:"payload",type:"BLOB"}],rows:[[4096]],rowsLimited:true,columnsLimited:true};
const second:SqliteTable = {columns:[{name:"description",type:"TEXT"}],rows:[["Second table"]],rowsLimited:false,columnsLimited:false};
mount(() => {
  let attempts = 0;
  return <SqlitePreview content={{tables:["Alpha","Beta"],tablesLimited:false,first}} zh={false}
    request="test/request.previewreq" scale={1} headerInset={0} openingSize={{width:560,height:350}}
    onActionFocus={() => {}} loadTable={async () => {
      if (++attempts === 1) throw Error("Locked table");
      return second;
    }}/>;
});
